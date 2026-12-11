#include "filetx/transaction.hpp"
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>

namespace filetx {

// --- utils --- //

namespace utils {

bool isFile(const stdfs::path& path)
{
    return !isLink(path) && stdfs::status(path).type() == stdfs::file_type::regular;
}

bool isDirectory(const stdfs::path& path)
{
    return !isLink(path) && stdfs::status(path).type() == stdfs::file_type::directory;
}

bool isLink(const stdfs::path& path)
{
    return stdfs::symlink_status(path).type() == stdfs::file_type::symlink;
}

void createFolders(const stdfs::path& dir, stdfs::path& createdRoot)
{
    if (isLink(dir)) throw TransactionError("Links are not supported when creating directories");

    if (stdfs::exists(dir))
    {
        if (isDirectory(dir)) return;

        throw TransactionError("Cannot create directory " + dir.string() + ": a file already exists with that name");
    }

    createFolders(dir.parent_path(), createdRoot);

    auto newPath = stdfs::absolute(dir).lexically_normal();

    std::error_code ec;
    auto created = stdfs::create_directory(newPath, ec);
    if (!created || ec) throw TransactionError("Could not create directory " + newPath.string() + ": " + ec.message());

    if (createdRoot.empty()) createdRoot = newPath;
}

bool isSubPath(const stdfs::path& child, const stdfs::path& parent)
{
    auto c = stdfs::weakly_canonical(child);
    auto p = stdfs::weakly_canonical(parent);

    auto ci = c.begin();
    auto pi = p.begin();

    for (; pi != p.end(); ++pi, ++ci)
    {
        if (ci == c.end() || *ci != *pi) return false;
    }

    return true;
}

void move(const stdfs::path& src, const stdfs::path& dest)
{
    std::error_code ec;
    stdfs::rename(src, dest, ec);
    if (!ec) return;

    if (ec == std::errc::cross_device_link) // the source and destination are on different devices
    {
        stdfs::copy(src, dest, stdfs::copy_options::recursive, ec);
        if (ec)
        {
            stdfs::remove_all(dest);

            throw TransactionError(
                "Could not move " + src.string() + " from a device to " + dest.string() + " in another one: " + ec.message());
        }

        stdfs::remove_all(src, ec);
        if (ec)
        {
            throw TransactionError(
                "Could not remove " + src.string() + " after a move. A copy at " + dest.string()
                + " may have been left behind.");
        }
    }
    else throw TransactionError("Could not move " + src.string() + " to " + dest.string() + ": " + ec.message());
}

} // namespace utils


// --- TransactionError --- //

TransactionError::TransactionError(const std::string& message) : std::runtime_error(message)
{
}


// --- Transaction --- //

std::mutex Transaction::s_commitMutex;

Transaction::Id Transaction::generateId()
{
    std::random_device rd;

    std::mt19937_64 gen(rd());

    std::uniform_int_distribution<unsigned long long> dist;

    std::ostringstream out;
    out << std::hex << dist(gen) << dist(gen);

    return out.str();
}

Transaction::Transaction() : m_id(generateId()), m_active(true)
{
}

stdfs::path Transaction::makeWorkDir(const stdfs::path& path)
{
    auto workDir = path / (".filetx_" + m_id);

    m_workDirs.insert(workDir);

    return workDir;
}

void Transaction::createDirectory(const stdfs::path& path)
{
    std::lock_guard lock(m_mutex);

    if (!m_active) throw TransactionError("Transaction not available");

    if (path.empty()) throw TransactionError("Path must not be empty");

    if (path.is_relative()) throw TransactionError("Path must be absolute");

    if (utils::isLink(path)) throw TransactionError("Links are not supported when creating directories");

    auto createdRoot = std::make_shared<stdfs::path>(); // commit-time root of the created folders, to be removed on rollback

    Op op;
    op.apply = [=] { utils::createFolders(path, *createdRoot); };
    op.undo = [=]
    {
        if (!createdRoot->empty()) stdfs::remove_all(*createdRoot);
    };

    m_opSequence.push_back(std::move(op));
}

void Transaction::editFile(const stdfs::path& path, std::string content)
{
    editFileImpl(
        path,
        [content = std::move(content)](const stdfs::path& outputPath)
        {
            std::ofstream ofs(outputPath, std::ios::binary | std::ios::trunc);

            if (!ofs) throw TransactionError("Failed to open file " + outputPath.string() + " for writing");

            ofs.write(content.data(), static_cast<std::streamsize>(content.size()));

            if (!ofs) throw TransactionError("Failed to write to file " + outputPath.string());

            ofs.close();

            if (!ofs) throw TransactionError("Failed to close file " + outputPath.string() + " after writing");
        });
}

void Transaction::editFile(const stdfs::path& path, std::istream& content)
{
    editFileImpl(
        path,
        [&content](const stdfs::path& outputPath)
        {
            std::ofstream ofs(outputPath, std::ios::binary | std::ios::trunc);

            if (!ofs) throw TransactionError("Failed to open file " + outputPath.string() + " for writing");

            for (char buffer[8192]; true;)
            {
                content.read(buffer, sizeof(buffer));

                if (auto bytesRead = content.gcount(); bytesRead > 0)
                {
                    ofs.write(buffer, bytesRead);

                    if (!ofs) throw TransactionError("Failed to write to file " + outputPath.string());
                }

                if (content.eof()) break;
                if (content.bad() || content.fail())
                {
                    throw TransactionError("Failed to read content stream while editing " + outputPath.string());
                }
            }

            ofs.close();

            if (!ofs) throw TransactionError("Failed to close file " + outputPath.string() + " after writing");
        });
}

void Transaction::editFileImpl(const stdfs::path& path, std::function<void(const stdfs::path&)> writeContent)
{
    std::lock_guard lock(m_mutex);

    if (!m_active) throw TransactionError("Transaction not available");

    if (path.empty()) throw TransactionError("Path must not be empty");

    if (path.is_relative()) throw TransactionError("Path must be absolute");

    std::function<stdfs::path(const stdfs::path&)> findExistingParent = [&](const stdfs::path& path)
    { return stdfs::exists(path) ? path : findExistingParent(path.parent_path()); };

    auto existingParent = findExistingParent(path.parent_path()); // where to create the work dir: path may not exist yet

    auto workDir = makeWorkDir(existingParent);
    auto bakPath = workDir / generateId();

    Op backupOp;
    backupOp.runChecks = [=]
    {
        if (utils::isLink(path)) throw TransactionError("Links are not supported by edit operation");

        if (stdfs::exists(path) && !utils::isFile(path))
        {
            throw TransactionError("Only files are supported by edit operation");
        }
    };
    backupOp.apply = [=]
    {
        if (stdfs::exists(path))
        {
            std::error_code ec;
            auto copied = stdfs::copy_file(path, bakPath, ec);
            if (!copied || ec) throw TransactionError("Failed to backup file " + path.string() + ": " + ec.message());
        }
    };
    m_opSequence.push_back(std::move(backupOp));

    Op editOp;
    editOp.apply = [=] { writeContent(path); };
    editOp.undo = [=]
    {
        if (!stdfs::exists(bakPath)) stdfs::remove(path);
        else
        {
            std::error_code ec;
            stdfs::remove(path, ec);
            if (ec)
            {
                throw TransactionError(
                    "Failed to remove edited file " + path.string() + " before restoring its backup: " + ec.message());
            }

            auto copied = stdfs::copy_file(bakPath, path, ec);
            if (!copied || ec)
            {
                throw TransactionError(
                    "Failed to restore file " + path.string() + " from " + bakPath.string() + ": " + ec.message());
            }
        }
    };
    m_opSequence.push_back(std::move(editOp));
}

void Transaction::remove(const stdfs::path& path)
{
    std::lock_guard lock(m_mutex);

    if (!m_active) throw TransactionError("Transaction not available");

    if (path.empty()) throw TransactionError("Path must not be empty");

    if (path.is_relative()) throw TransactionError("Path must be absolute");

    if (path.root_path() == path) throw TransactionError("Cannot remove root paths");

    // extra check to avoid creating a work dir in a non-existing parent directory, which would fail
    if (!stdfs::exists(path.parent_path())) throw TransactionError("Parent directory of " + path.string() + " does not exist");

    auto workDir = makeWorkDir(path.parent_path());

    auto bakPath = workDir / generateId();

    Op op;
    op.runChecks = [=]
    {
        if (utils::isLink(path)) throw TransactionError("Only files and directory are supported by remove operation");
    };
    op.apply = [=] // backup the original file to be able to restore it on rollback
    {
        if (stdfs::exists(path)) utils::move(path, bakPath);
    };
    op.undo = [=]
    {
        if (stdfs::exists(bakPath)) utils::move(bakPath, path);
    };

    m_opSequence.push_back(std::move(op));
}

void Transaction::rename(const stdfs::path& path, const std::string& newName)
{
    std::lock_guard lock(m_mutex);

    if (!m_active) throw TransactionError("Transaction not available");

    if (path.empty()) throw TransactionError("Path must not be empty");

    if (path.is_relative()) throw TransactionError("Path must be absolute");

    if (path.root_path() == path) throw TransactionError("Cannot rename root paths");

    if (newName.empty()) throw TransactionError("New name must not be empty");

    auto newPath = path.parent_path() / newName;

    if (newPath.parent_path() != path.parent_path() || newName.find(stdfs::path::preferred_separator) != std::string::npos)
    {
        throw TransactionError(
            "New name must not contain path separators and must be in the same directory as the original path");
    }

    Op op;
    op.runChecks = [=]
    {
        if (utils::isLink(path)) throw TransactionError("Links are not supported by rename operation");

        if (!stdfs::exists(path))
        {
            throw TransactionError("Cannot rename " + path.string() + ": file or directory does not exist");
        }

        if (utils::isLink(newPath) || stdfs::exists(newPath))
        {
            throw TransactionError(
                "Cannot rename " + path.string() + " to " + newName + ": a file or directory already exists with that name");
        }
    };
    op.apply = [=]
    {
        std::error_code ec;
        stdfs::rename(path, newPath, ec);
        if (ec) throw TransactionError("Failed to rename file " + path.string() + ": " + ec.message());
    };
    op.undo = [=]
    {
        if (!stdfs::exists(path)) stdfs::rename(newPath, path);
    };

    m_opSequence.push_back(std::move(op));
}

void Transaction::move(const stdfs::path& path, const stdfs::path& destination)
{
    std::lock_guard lock(m_mutex);

    if (!m_active) throw TransactionError("Transaction not available");

    if (path.empty()) throw TransactionError("Path must not be empty");

    if (path.is_relative()) throw TransactionError("Path must be absolute");

    if (path.root_path() == path) throw TransactionError("Cannot move root paths");

    if (destination.empty()) throw TransactionError("Destination path must not be empty");

    if (destination.is_relative()) throw TransactionError("Destination path must be absolute");

    auto destFile = destination / path.filename();

    Op op;
    op.runChecks = [=]
    {
        if (utils::isLink(path)) throw TransactionError("Links are not supported by move operation");

        if (!stdfs::exists(path))
        {
            throw TransactionError("Cannot move " + path.string() + ": file or directory does not exist");
        }

        if (!stdfs::exists(destination))
        {
            throw TransactionError("Destination path " + destination.string() + " must exist");
        }

        if (!utils::isDirectory(destination))
        {
            throw TransactionError("Destination path " + destination.string() + " must be a directory");
        }

        if (utils::isLink(destFile) || stdfs::exists(destFile))
        {
            throw TransactionError("A file or directory named " + destFile.string() + " already exists");
        }
    };
    op.apply = [=] { utils::move(path, destFile); };
    op.undo = [=]
    {
        if (!stdfs::exists(path)) utils::move(destFile, path);
    };

    m_opSequence.push_back(std::move(op));
}

void Transaction::commit()
{
    std::lock_guard lock(m_mutex), globalLock(s_commitMutex);

    if (!m_active) throw TransactionError("Transaction not available");

    m_active = false; // prevent further operations from being added to the transaction

    if (m_opSequence.empty()) throw TransactionError("Nothing to execute");

    for (auto it = m_workDirs.begin(), e = m_workDirs.end(); it != e; ++it)
    {
        auto& workDir = *it;

        auto existingPath = workDir.string(); // copy before possible erasure

        if (utils::isLink(workDir) || stdfs::exists(workDir))
        {
            m_workDirs.erase(it, e); // remove the current and next workDirs to avoid deletion in cleanup()

            cleanup();

            throw TransactionError("WORKDIR path already exists at " + existingPath);
        }

        std::error_code ec;
        auto created = stdfs::create_directory(workDir, ec);
        if (!created || ec)
        {
            m_workDirs.erase(it, e); // remove the current and next workDirs to avoid deletion in cleanup()

            cleanup();

            throw TransactionError("Could not create WORKDIR path at " + existingPath + ": " + ec.message());
        }
    }

    auto rollbackIdx = -1; // index of the last attempted operation, to be used for rollback in case of error

    for (auto& op : m_opSequence)
    {
        try
        {
            if (op.runChecks) op.runChecks();

            ++rollbackIdx;

            op.apply();
        }
        catch (const std::exception& e)
        {
            std::cerr << "Commit error. Rolling back... " << std::endl;

            std::vector<std::string> rollbackErrors;

            for (; rollbackIdx >= 0; --rollbackIdx)
            {
                try
                {
                    if (auto& op = m_opSequence.at(rollbackIdx); op.undo) op.undo();
                }
                catch (const std::exception& e1)
                {
                    rollbackErrors.push_back(e1.what()); // collecting errors and keep going with the rollback
                }
            }

            if (!rollbackErrors.empty())
            {
                std::string msg("Error(s) encountered during rollback:");

                for (auto& err : rollbackErrors) msg += '\n' + err;

                throw TransactionError(msg);
            }

            cleanup();

            throw TransactionError(e.what());
        }
    }

    cleanup();
}

void Transaction::cleanup()
{
    m_opSequence.clear();

    for (auto& workDir : m_workDirs)
    {
        std::error_code ec;
        stdfs::remove_all(workDir, ec);
        if (ec) std::cout << "Warning: could not erase the transaction work dir " << workDir.string();
    }
}

} // namespace filetx
