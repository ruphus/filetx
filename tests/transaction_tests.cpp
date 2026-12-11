#include <filetx/transaction.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>

namespace stdfs = std::filesystem;

namespace {

class TestFailure : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

void check(bool condition, const char* expression, const char* file, int line)
{
    if (!condition)
    {
        std::ostringstream message;
        message << file << ':' << line << ": check failed: " << expression;
        throw TestFailure(message.str());
    }
}

#define CHECK(expression) check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

class TempDirectory
{
public:
    TempDirectory()
    {
        static std::atomic<unsigned long long> sequence{ 0 };
        const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_path = stdfs::temp_directory_path()
                 / ("filetx-tests-" + std::to_string(timestamp) + "-" + std::to_string(sequence.fetch_add(1)));
        stdfs::create_directories(m_path);
    }

    ~TempDirectory()
    {
        std::error_code ec;
        stdfs::remove_all(m_path, ec);
    }

    const stdfs::path& path() const { return m_path; }

private:
    stdfs::path m_path;
};

std::string readFile(const stdfs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw TestFailure("Could not open file for reading: " + path.string());
    return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
}

void writeFile(const stdfs::path& path, const std::string& content)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) throw TestFailure("Could not open file for writing: " + path.string());
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!stream) throw TestFailure("Could not write file: " + path.string());
}

void expectTransactionError(const std::function<void()>& operation)
{
    auto caught = false;
    try
    {
        operation();
    }
    catch (const filetx::TransactionError&)
    {
        caught = true;
    }
    CHECK(caught);
}

void checkNoWorkDirectories(const stdfs::path& root)
{
    for (const auto& entry : stdfs::recursive_directory_iterator(root))
    {
        CHECK(entry.path().filename().string().find(".filetx_") != 0);
    }
}

void testFilesystemUtilities()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto file = root / "regular.txt";
    const auto directory = root / "directory";
    writeFile(file, "data");
    stdfs::create_directory(directory);

    CHECK(filetx::utils::isFile(file));
    CHECK(!filetx::utils::isDirectory(file));
    CHECK(filetx::utils::isDirectory(directory));
    CHECK(!filetx::utils::isFile(directory));
    CHECK(!filetx::utils::isLink(file));
    CHECK(!filetx::utils::isFile(root / "missing"));
    CHECK(!filetx::utils::isDirectory(root / "missing"));

    CHECK(filetx::utils::isSubPath(directory / "child", root));
    CHECK(filetx::utils::isSubPath(root, root));
    CHECK(!filetx::utils::isSubPath(root / "sibling", root / "sibling-prefix"));
    CHECK(!filetx::utils::isSubPath(root, directory));
}

void testCreateFoldersCreatesOnlyMissingDirectories()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto target = root / "one" / "two" / "three";
    stdfs::path createdRoot;

    filetx::utils::createFolders(target, createdRoot);

    CHECK(stdfs::is_directory(target));
    CHECK(createdRoot == root / "one");

    const auto priorCreatedRoot = createdRoot;
    filetx::utils::createFolders(target, createdRoot);
    CHECK(createdRoot == priorCreatedRoot);

    stdfs::path noCreationRoot;
    filetx::utils::createFolders(root, noCreationRoot);
    CHECK(noCreationRoot.empty());
}

void testCreateFoldersRejectsNonDirectoryComponents()
{
    TempDirectory temp;
    const auto file = temp.path() / "file";
    writeFile(file, "content");

    stdfs::path createdRoot;
    expectTransactionError([&] { filetx::utils::createFolders(file / "child", createdRoot); });
    CHECK(createdRoot.empty());
    CHECK(readFile(file) == "content");
}

void testCreateDirectoryCommitAndExistingDirectory()
{
    TempDirectory temp;
    const auto target = temp.path() / "nested" / "directory";

    filetx::Transaction transaction;
    transaction.createDirectory(target);
    transaction.commit();

    CHECK(stdfs::is_directory(target));
    checkNoWorkDirectories(temp.path());

    filetx::Transaction existing;
    existing.createDirectory(target);
    existing.commit();
    CHECK(stdfs::is_directory(target));
}

void testCreateDirectoryFailureRollsBackCreatedParents()
{
    TempDirectory temp;
    const auto target = temp.path() / "new-parent" / "child";
    filetx::Transaction transaction;
    transaction.createDirectory(target);
    transaction.rename(temp.path() / "missing", "renamed");

    expectTransactionError([&] { transaction.commit(); });
    CHECK(!stdfs::exists(target));
    CHECK(!stdfs::exists(temp.path() / "new-parent"));
    checkNoWorkDirectories(temp.path());
}

void testCreateDirectoryRejectsFileCollision()
{
    TempDirectory temp;
    const auto file = temp.path() / "not-a-directory";
    writeFile(file, "preserve");

    filetx::Transaction transaction;
    transaction.createDirectory(file / "child");
    expectTransactionError([&] { transaction.commit(); });

    CHECK(readFile(file) == "preserve");
    CHECK(!stdfs::exists(file / "child"));
}

void testEditFileCreatesReplacesAndWritesBinaryContent()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto existing = root / "existing.txt";
    const auto created = root / "new" / "created.bin";
    const std::string binaryContent("a\0b\xff", 4);
    writeFile(existing, "before");

    filetx::Transaction transaction;
    transaction.editFile(existing, "after");
    transaction.createDirectory(created.parent_path());
    transaction.editFile(created, binaryContent);
    transaction.commit();

    CHECK(readFile(existing) == "after");
    CHECK(readFile(created) == binaryContent);
    checkNoWorkDirectories(root);
}

void testEditFileWithEmptyContent()
{
    TempDirectory temp;
    const auto path = temp.path() / "empty.txt";
    writeFile(path, "previous content");

    filetx::Transaction transaction;
    transaction.editFile(path, "");
    transaction.commit();

    CHECK(stdfs::exists(path));
    CHECK(stdfs::file_size(path) == 0);
}

void testEditFileFromStreamWritesBytesFromCurrentPosition()
{
    TempDirectory temp;
    const auto path = temp.path() / "streamed.bin";
    const std::string inputBytes("skip:a\0b\xff", 9);
    std::istringstream content(inputBytes, std::ios::binary);
    content.seekg(5);

    filetx::Transaction transaction;
    transaction.editFile(path, content);
    transaction.commit();

    CHECK(readFile(path) == std::string("a\0b\xff", 4));
    CHECK(content.eof());
}

void testEditFileFromEmptyStreamCreatesEmptyFile()
{
    TempDirectory temp;
    const auto path = temp.path() / "empty-stream.txt";
    std::istringstream content;

    filetx::Transaction transaction;
    transaction.editFile(path, content);
    transaction.commit();

    CHECK(stdfs::exists(path));
    CHECK(stdfs::file_size(path) == 0);
}

void testEditFileFromFailingStreamRollsBackOriginal()
{
    TempDirectory temp;
    const auto path = temp.path() / "original.txt";
    writeFile(path, "preserve me");
    std::istringstream content("unreadable");
    content.setstate(std::ios::badbit);

    filetx::Transaction transaction;
    transaction.editFile(path, content);
    expectTransactionError([&] { transaction.commit(); });

    CHECK(readFile(path) == "preserve me");
    checkNoWorkDirectories(temp.path());
}

void testEditFileRollbackRestoresOriginalAndRemovesNewFile()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto original = root / "original.txt";
    const auto created = root / "created.txt";
    writeFile(original, "preserve me");

    filetx::Transaction transaction;
    transaction.editFile(original, "replacement");
    transaction.editFile(created, "temporary");
    transaction.rename(root / "does-not-exist", "renamed");

    expectTransactionError([&] { transaction.commit(); });
    CHECK(readFile(original) == "preserve me");
    CHECK(!stdfs::exists(created));
    checkNoWorkDirectories(root);
}

void testEditFileRestoresFileCreatedAfterStaging()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto target = root / "created-after-staging.txt";

    filetx::Transaction transaction;
    transaction.editFile(target, "transaction content");
    writeFile(target, "external content");
    transaction.rename(root / "missing", "renamed");

    expectTransactionError([&] { transaction.commit(); });
    CHECK(readFile(target) == "external content");
    checkNoWorkDirectories(root);
}

void testEditFileCommitFailsWhenParentIsMissing()
{
    TempDirectory temp;
    const auto target = temp.path() / "missing-parent" / "file.txt";

    filetx::Transaction transaction;
    transaction.editFile(target, "content");

    expectTransactionError([&] { transaction.commit(); });
    CHECK(!stdfs::exists(target.parent_path()));
    checkNoWorkDirectories(temp.path());
}

void testEditFileRejectsDirectoryTarget()
{
    TempDirectory temp;
    const auto directory = temp.path() / "directory";
    stdfs::create_directory(directory);

    filetx::Transaction transaction;
    transaction.editFile(directory, "not a directory anymore");
    expectTransactionError([&] { transaction.commit(); });
    CHECK(stdfs::is_directory(directory));
}

void testRemoveFileAndDirectory()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto file = root / "remove.txt";
    const auto directory = root / "remove-directory";
    writeFile(file, "remove me");
    stdfs::create_directories(directory / "nested");
    writeFile(directory / "nested" / "child.txt", "child");

    filetx::Transaction transaction;
    transaction.remove(file);
    transaction.remove(directory);
    transaction.remove(root / "already-missing");
    transaction.commit();

    CHECK(!stdfs::exists(file));
    CHECK(!stdfs::exists(directory));
    checkNoWorkDirectories(root);
}

void testRemoveRollbackRestoresFileAndDirectory()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto file = root / "restore.txt";
    const auto directory = root / "restore-directory";
    writeFile(file, "restored file");
    stdfs::create_directories(directory / "nested");
    writeFile(directory / "nested" / "child.txt", "restored child");

    filetx::Transaction transaction;
    transaction.remove(file);
    transaction.remove(directory);
    transaction.rename(root / "missing", "renamed");

    expectTransactionError([&] { transaction.commit(); });
    CHECK(readFile(file) == "restored file");
    CHECK(readFile(directory / "nested" / "child.txt") == "restored child");
    checkNoWorkDirectories(root);
}

void testRenameCommitAndRollback()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto source = root / "old-name.txt";
    const auto renamed = root / "new-name.txt";
    writeFile(source, "rename me");

    filetx::Transaction transaction;
    transaction.rename(source, "new-name.txt");
    transaction.commit();
    CHECK(!stdfs::exists(source));
    CHECK(readFile(renamed) == "rename me");

    filetx::Transaction rollback;
    rollback.rename(renamed, "old-name.txt");
    rollback.rename(root / "missing", "other-name.txt");
    expectTransactionError([&] { rollback.commit(); });
    CHECK(!stdfs::exists(source));
    CHECK(readFile(renamed) == "rename me");
}

void testRenameRejectsMissingSourceAndOccupiedDestination()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto source = root / "source.txt";
    const auto occupied = root / "occupied.txt";
    writeFile(source, "source");
    writeFile(occupied, "destination");

    filetx::Transaction missing;
    missing.rename(root / "missing.txt", "renamed.txt");
    expectTransactionError([&] { missing.commit(); });

    filetx::Transaction collision;
    collision.rename(source, "occupied.txt");
    expectTransactionError([&] { collision.commit(); });
    CHECK(readFile(source) == "source");
    CHECK(readFile(occupied) == "destination");
}

void testMoveCommitAndRollback()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto source = root / "source.txt";
    const auto destination = root / "destination";
    stdfs::create_directory(destination);
    writeFile(source, "move me");

    filetx::Transaction transaction;
    transaction.move(source, destination);
    transaction.commit();
    CHECK(!stdfs::exists(source));
    CHECK(readFile(destination / source.filename()) == "move me");

    filetx::Transaction rollback;
    rollback.move(destination / source.filename(), root);
    rollback.rename(root / "missing", "renamed");
    expectTransactionError([&] { rollback.commit(); });
    CHECK(!stdfs::exists(root / source.filename()));
    CHECK(readFile(destination / source.filename()) == "move me");
}

void testMoveRejectsInvalidDestinationsAndCollisions()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto source = root / "source.txt";
    const auto destination = root / "destination";
    const auto fileDestination = root / "not-a-directory";
    stdfs::create_directory(destination);
    writeFile(source, "source");
    writeFile(fileDestination, "file");
    writeFile(destination / source.filename(), "occupied");

    filetx::Transaction missingDirectory;
    missingDirectory.move(source, root / "missing-directory");
    expectTransactionError([&] { missingDirectory.commit(); });

    filetx::Transaction notDirectory;
    notDirectory.move(source, fileDestination);
    expectTransactionError([&] { notDirectory.commit(); });

    filetx::Transaction collision;
    collision.move(source, destination);
    expectTransactionError([&] { collision.commit(); });
    CHECK(readFile(source) == "source");
    CHECK(readFile(destination / source.filename()) == "occupied");
}

void testOperationsRunInStagingOrder()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto oldPath = root / "old.txt";
    const auto newPath = root / "new.txt";
    writeFile(oldPath, "before");

    filetx::Transaction transaction;
    transaction.rename(oldPath, "new.txt");
    transaction.editFile(newPath, "after rename");
    transaction.commit();

    CHECK(!stdfs::exists(oldPath));
    CHECK(readFile(newPath) == "after rename");
}

void testRenameAndMoveDirectories()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto source = root / "old-directory";
    const auto renamed = root / "renamed-directory";
    const auto destination = root / "destination";
    stdfs::create_directories(source / "nested");
    stdfs::create_directory(destination);
    writeFile(source / "nested" / "child.txt", "directory contents");

    filetx::Transaction rename;
    rename.rename(source, "renamed-directory");
    rename.commit();
    CHECK(!stdfs::exists(source));
    CHECK(readFile(renamed / "nested" / "child.txt") == "directory contents");

    filetx::Transaction move;
    move.move(renamed, destination);
    move.commit();
    CHECK(!stdfs::exists(renamed));
    CHECK(readFile(destination / renamed.filename() / "nested" / "child.txt") == "directory contents");
}

void testInvalidPathsAreRejectedWhenStaged()
{
    const stdfs::path relative("relative.txt");
    const stdfs::path empty;
    const auto absolute = stdfs::current_path() / "filetx-test-path";
    const auto rootPath = stdfs::current_path().root_path();

    expectTransactionError([&] { filetx::Transaction().createDirectory(empty); });
    expectTransactionError([&] { filetx::Transaction().createDirectory(relative); });
    expectTransactionError([&] { filetx::Transaction().editFile(empty, ""); });
    expectTransactionError([&] { filetx::Transaction().editFile(relative, ""); });
    expectTransactionError([&] { filetx::Transaction().remove(empty); });
    expectTransactionError([&] { filetx::Transaction().remove(relative); });
    expectTransactionError([&] { filetx::Transaction().remove(rootPath); });
    expectTransactionError([&] { filetx::Transaction().rename(empty, "name"); });
    expectTransactionError([&] { filetx::Transaction().rename(relative, "name"); });
    expectTransactionError([&] { filetx::Transaction().rename(rootPath, "name"); });
    expectTransactionError([&] { filetx::Transaction().rename(absolute, ""); });
    expectTransactionError([&] { filetx::Transaction().rename(absolute, "sub/name"); });
    expectTransactionError([&] { filetx::Transaction().move(empty, absolute); });
    expectTransactionError([&] { filetx::Transaction().move(relative, absolute); });
    expectTransactionError([&] { filetx::Transaction().move(rootPath, absolute); });
    expectTransactionError([&] { filetx::Transaction().move(absolute, relative); });
}

void testEmptyAndAlreadyCommittedTransactionsRejectFurtherUse()
{
    filetx::Transaction empty;
    expectTransactionError([&] { empty.commit(); });
    expectTransactionError([&] { empty.createDirectory(stdfs::current_path() / "after-empty-commit"); });

    TempDirectory temp;
    filetx::Transaction transaction;
    transaction.createDirectory(temp.path() / "created");
    transaction.commit();
    expectTransactionError([&] { transaction.commit(); });
    expectTransactionError([&] { transaction.remove(temp.path() / "created"); });
}

void testAbandonedTransactionDoesNotChangeTargets()
{
    TempDirectory temp;
    const auto target = temp.path() / "not-created.txt";
    {
        filetx::Transaction transaction;
        transaction.editFile(target, "staged only");
    }
    CHECK(!stdfs::exists(target));
    checkNoWorkDirectories(temp.path());
}

void testSymbolicLinksAreRejectedWhenSupported()
{
    TempDirectory temp;
    const auto root = temp.path();
    const auto outside = root / "outside";
    const auto link = root / "directory-link";
    const auto fileLink = root / "file-link";
    stdfs::create_directories(outside);
    writeFile(outside / "keep.txt", "untouched");

    std::error_code ec;
    stdfs::create_directory_symlink(outside, link, ec);
    if (ec)
    {
        std::cout << "  SKIP symlink checks: " << ec.message() << '\n';
        return;
    }

    CHECK(filetx::utils::isLink(link));
    CHECK(!filetx::utils::isDirectory(link));
    stdfs::path createdRoot;
    expectTransactionError([&] { filetx::utils::createFolders(link / "child", createdRoot); });
    CHECK(!stdfs::exists(outside / "child"));

    filetx::Transaction createLinkTarget;
    expectTransactionError([&] { createLinkTarget.createDirectory(link); });

    ec.clear();
    stdfs::create_symlink(outside / "keep.txt", fileLink, ec);
    if (!ec)
    {
        CHECK(filetx::utils::isLink(fileLink));
        CHECK(!filetx::utils::isFile(fileLink));

        filetx::Transaction editLinkTarget;
        editLinkTarget.editFile(fileLink, "must not overwrite");
        expectTransactionError([&] { editLinkTarget.commit(); });
        CHECK(readFile(outside / "keep.txt") == "untouched");

        filetx::Transaction removeFileLink;
        removeFileLink.remove(fileLink);
        expectTransactionError([&] { removeFileLink.commit(); });
        CHECK(stdfs::is_symlink(fileLink));
    }

    filetx::Transaction removeLink;
    removeLink.remove(link);
    expectTransactionError([&] { removeLink.commit(); });
    CHECK(stdfs::is_symlink(link));
}

void runTest(const char* name, const std::function<void()>& test, int& passed, int& failed)
{
    try
    {
        test();
        ++passed;
        std::cout << "[PASS] " << name << '\n';
    }
    catch (const std::exception& error)
    {
        ++failed;
        std::cerr << "[FAIL] " << name << ": " << error.what() << '\n';
    }
}

} // namespace

int main()
{
    int passed = 0;
    int failed = 0;

    runTest("filesystem utility queries and path containment", testFilesystemUtilities, passed, failed);
    runTest("createFolders creates missing directories", testCreateFoldersCreatesOnlyMissingDirectories, passed, failed);
    runTest("createFolders rejects file components", testCreateFoldersRejectsNonDirectoryComponents, passed, failed);
    runTest("createDirectory commit and existing directory", testCreateDirectoryCommitAndExistingDirectory, passed, failed);
    runTest("createDirectory rollback", testCreateDirectoryFailureRollsBackCreatedParents, passed, failed);
    runTest("createDirectory file collision", testCreateDirectoryRejectsFileCollision, passed, failed);
    runTest("editFile create, replace, and binary content", testEditFileCreatesReplacesAndWritesBinaryContent, passed, failed);
    runTest("editFile empty content", testEditFileWithEmptyContent, passed, failed);
    runTest(
        "editFile stream writes bytes from current position",
        testEditFileFromStreamWritesBytesFromCurrentPosition,
        passed,
        failed);
    runTest("editFile empty stream", testEditFileFromEmptyStreamCreatesEmptyFile, passed, failed);
    runTest("editFile stream failure rollback", testEditFileFromFailingStreamRollsBackOriginal, passed, failed);
    runTest("editFile rollback", testEditFileRollbackRestoresOriginalAndRemovesNewFile, passed, failed);
    runTest("editFile restores a file that appears after staging", testEditFileRestoresFileCreatedAfterStaging, passed, failed);
    runTest("editFile missing parent failure", testEditFileCommitFailsWhenParentIsMissing, passed, failed);
    runTest("editFile rejects directory target", testEditFileRejectsDirectoryTarget, passed, failed);
    runTest("remove files, directories, and missing targets", testRemoveFileAndDirectory, passed, failed);
    runTest("remove rollback", testRemoveRollbackRestoresFileAndDirectory, passed, failed);
    runTest("rename commit and rollback", testRenameCommitAndRollback, passed, failed);
    runTest(
        "rename missing source and occupied destination", testRenameRejectsMissingSourceAndOccupiedDestination, passed, failed);
    runTest("move commit and rollback", testMoveCommitAndRollback, passed, failed);
    runTest("move destination validation", testMoveRejectsInvalidDestinationsAndCollisions, passed, failed);
    runTest("staged operation ordering", testOperationsRunInStagingOrder, passed, failed);
    runTest("rename and move directories", testRenameAndMoveDirectories, passed, failed);
    runTest("invalid paths rejected during staging", testInvalidPathsAreRejectedWhenStaged, passed, failed);
    runTest("transaction lifecycle errors", testEmptyAndAlreadyCommittedTransactionsRejectFurtherUse, passed, failed);
    runTest("abandoned transaction has no filesystem effects", testAbandonedTransactionDoesNotChangeTargets, passed, failed);
    runTest("symbolic-link rejection", testSymbolicLinksAreRejectedWhenSupported, passed, failed);

    std::cout << passed << " test cases passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
