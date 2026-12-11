#ifndef FILETX_TRANSACTION_HPP
#define FILETX_TRANSACTION_HPP

#include "export.h"

#include <filesystem>
#include <functional>
#include <istream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace filetx {

namespace stdfs = std::filesystem;


// --- utils --- //

namespace utils {

/**
 * Tests whether @p path resolves to a regular file. *
 * Filesystem errors may be reported by throwing a standard filesystem exception.
 *
 * @param path The path to inspect.
 * @return true if the resolved object is a regular file; otherwise false.
 */
FILETX_EXPORT bool isFile(const stdfs::path& path);

/**
 * Tests whether @p path resolves to a directory.
 * Filesystem errors may be reported by throwing a standard filesystem exception.
 *
 * @param path The path to inspect.
 * @return true if the resolved object is a directory; otherwise false.
 */
FILETX_EXPORT bool isDirectory(const stdfs::path& path);

/**
 * Tests whether the final component of @p path is a symbolic link.
 *
 * Filesystem errors may be reported by throwing a standard filesystem exception.
 *
 * @param path The path to inspect.
 * @return true if the final path component is a symbolic link; otherwise false.
 */
FILETX_EXPORT bool isLink(const stdfs::path& path);

/**
 * Creates @p dir and any missing parent directories.
 * Existing directories are left in place. A non-directory path component or a symbolic link encountered in the directory chain
 * causes an exception. When this call creates one or more directories, @p createdRoot is set to the highest (shallowest)
 * directory created by this call; it is left unchanged if no directory is created.
 *
 * @param dir The directory path to create; it must be absolute.
 * @param createdRoot Receives the highest directory created by this call.
 * @throws TransactionError If a path component is a symbolic link or conflicts with a non-directory.
 * @throws std::filesystem::filesystem_error If a filesystem operation fails.
 */
FILETX_EXPORT void createFolders(const stdfs::path& dir, stdfs::path& createdRoot);

/**
 * Tests whether @p child is equal to or below @p parent in the filesystem hierarchy. The paths are weakly canonicalized before
 * comparison.
 *
 * @param child The path to inspect.
 * @param parent The candidate parent path.
 * @return true if @p child is at or below @p parent; otherwise false.
 */
FILETX_EXPORT bool isSubPath(const stdfs::path& child, const stdfs::path& parent);

/**
 * Moves a file or directory from @p src to @p dest.
 * The operation first attempts a filesystem rename. If the paths are on different devices, it falls back to a recursive copy
 * followed by removal of the source. A failure during this fallback can leave a partial destination or leave both source and
 * destination present.
 *
 * @param src The source filesystem path.
 * @param dest The destination path, which must not already exist.
 * @throws TransactionError If the move or cross-device fallback fails.
 */
FILETX_EXPORT void move(const stdfs::path& src, const stdfs::path& dest);

} // namespace utils


// --- Transaction --- //

/**
 * Stages filesystem changes and applies them in order when @ref commit is called.
 *
 * Operations are recorded by the member functions and are not performed during staging. At commit time, each operation's checks
 * and changes run in sequence. If applying an operation throws, the transaction attempts to undo that operation and earlier
 * operations whose application was attempted, in reverse order. If a precondition check throws, that operation has not been
 * applied and is not undone. Rollback is best-effort: an undo failure is reported, but cannot guarantee restoration.
 *
 * Calls to member functions on the same instance are internally serialized; the order of concurrently staged operations depends
 * on which call acquires the lock first. Commits from `Transaction` objects in this process are also serialized with one
 * another. This is not a crash-safe transaction, and external filesystem changes are not serialized with this object.
 *
 * A transaction can be committed only once. After a commit attempt starts, the transaction is no longer available for staging
 * or another commit, whether the attempt succeeds or fails.
 */
class FILETX_EXPORT Transaction
{
public:
    /** Opaque identifier type used to distinguish transaction work directories. */
    using Id = std::string;

    /**
     * Callbacks describing one staged operation.
     * 'runChecks' validates preconditions immediately before applying the operation. 'apply' performs the operation, and 'undo'
     * attempts to reverse its effects if this or a later operation fails. Any callback may throw; an absent callback is
     * skipped.
     */
    struct Op
    {
        std::function<void()> runChecks;
        std::function<void()> apply;
        std::function<void()> undo;
    };

private:
    /**
     * Records and returns this transaction's reserved work-directory path beneath @p path. The directory itself is created
     * during commit.
     * The caller must hold @c m_mutex while updating the work-directory set.
     */
    stdfs::path makeWorkDir(const stdfs::path& path);

    /** Stages a file edit using a writer callback invoked during commit. */
    void editFileImpl(const stdfs::path& path, std::function<void(const stdfs::path&)> writeContent);

    /**
     * Clears staged operations and attempts to remove this transaction's work directories. Cleanup failures are reported as
     * warnings. The caller must hold @c m_mutex.
     */
    void cleanup();

    /** Generates a random identifier used for transaction and backup paths. */
    static Id generateId();

public:
    /** Creates an empty, active transaction. */
    explicit Transaction();

    Transaction(const Transaction&) = delete;
    Transaction(Transaction&&) = delete;

    Transaction& operator=(const Transaction&) = delete;
    Transaction& operator=(Transaction&&) = delete;

    /**
     * Stages creation of @p path and any missing parent directories.
     *
     * @param path Absolute path of the directory to create.
     * @throws TransactionError If the path is empty, relative, or its final component is a symbolic link. Other path conflicts
     * or filesystem errors can be reported during @ref commit.
     */
    void createDirectory(const stdfs::path& path);

    /**
     * Stages writing @p content to @p path, creating or replacing a regular file when committed. If the file exists at commit
     * time, its contents are backed up so they can be restored during rollback. The parent directory must exist when the
     * transaction is committed.
     *
     * @param path Absolute path of the file to write.
     * @param content Complete replacement contents; written as bytes.
     * @throws TransactionError If the path is empty or relative, or an existing parent path cannot be found while staging.
     */
    void editFile(const stdfs::path& path, std::string content);

    /**
     * Stages writing bytes read from @p content to @p path, creating or replacing a regular file when committed. The stream is
     * read from its current position until end-of-file during @ref commit, using bounded memory. Keep the stream alive and do
     * not modify or concurrently access it until the transaction has committed or failed. The stream is consumed. If the file
     * exists at commit time, its contents are backed up for rollback. The parent directory must exist when the transaction
     * commits.
     *
     * @param path Absolute path of the file to write.
     * @param content Input stream supplying the replacement file contents.
     * @throws TransactionError If the path is invalid, the stream fails while being read, or file writing/rollback fails.
     */
    void editFile(const stdfs::path& path, std::istream& content);

    /**
     * Stages removal of a file or directory. The target is moved to a private work directory so it can be restored if a
     * later operation fails. A target that does not exist when the operation is applied is treated as a no-op. Symbolic links
     * are not supported.
     *
     * @param path Absolute path of the file or directory to remove.
     * @throws TransactionError If the path is empty, relative, or a root path, or if its parent directory does not exist when
     * staged. Additional checks and filesystem failures may be reported during commit.
     */
    void remove(const stdfs::path& path);

    /**
     * Stages renaming @p path to @p newName in the same parent directory. Neither the source nor destination may be a symbolic
     * link; the source must exist and the destination must not exist when the operation is applied.
     *
     * @param path Absolute path of the file or directory to rename.
     * @param newName New name only, without directory components.
     * @throws TransactionError If an argument is invalid. Existence and filesystem checks are performed during commit and may
     * also fail.
     */
    void rename(const stdfs::path& path, const std::string& newName);

    /**
     * Stages moving @p path into the existing directory @p destination. The destination entry uses the source's filename and
     * must not already exist. Symbolic-link sources are not supported.
     *
     * @param path Absolute path of the file or directory to move.
     * @param destination Absolute path of the existing destination directory.
     * @throws TransactionError If an argument is invalid. Source/destination checks and filesystem failures may also be
     * reported during commit.
     */
    void move(const stdfs::path& path, const stdfs::path& destination);

    /**
     * Applies staged operations in order and releases transaction work files.
     *
     * A successful commit leaves the requested filesystem changes in place. If an operation fails, rollback is attempted and a
     * TransactionError is thrown. A transaction with no staged operations also throws. The transaction becomes unavailable once
     * this call begins, including when it fails.
     *
     * @throws TransactionError If the transaction is no longer active, is empty, an operation fails, or rollback encounters an
     * error.
     */
    void commit();

private:
    /** Unique identifier used to name this transaction's work directories. */
    Id m_id;

    /** Whether staging and commit are still permitted; protected by @c m_mutex. */
    bool m_active;

    /** Operations in staging order; accessed while holding @c m_mutex. */
    std::vector<Op> m_opSequence;

    /** Work-directory paths reserved for backups and removed during cleanup. */
    std::unordered_set<stdfs::path> m_workDirs;

    /** Protects this instance's staged operations, state, and work-directory set. */
    std::mutex m_mutex;

    /** Serializes commit execution across all transaction instances in this process. */
    static std::mutex s_commitMutex;
};


// --- TransactionError --- //

/**
 * Exception used to report invalid transaction requests and transaction execution, filesystem, or rollback failures.
 * This derives from `std::runtime_error`. The message describes the failure detected.
 */
class FILETX_EXPORT TransactionError : public std::runtime_error
{
public:
    /**
     * Creates a new transaction error with the specified message.
     *
     * @param message The error message.
     */
    explicit TransactionError(const std::string& message);
};

} // namespace filetx

#endif