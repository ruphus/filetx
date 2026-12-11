# filetx

![C++](https://img.shields.io/badge/c%2B%2B-%2300599C.svg?style=for-the-badge&logo=cplusplus&logoColor=white)
![CMake](https://img.shields.io/badge/CMake-%23008FBA.svg?style=for-the-badge&logo=cmake&logoColor=white)
![Linux](https://img.shields.io/badge/Linux-%23FCC624.svg?style=for-the-badge&logo=linux&logoColor=black)
![Windows](https://img.shields.io/badge/Windows-0078D6?style=for-the-badge&logo=windows&logoColor=white)
![Doxygen](https://img.shields.io/badge/doxygen-%232C4AA8.svg?style=for-the-badge&logo=doxygen&logoColor=white)
![Visual Studio](https://img.shields.io/badge/Visual_Studio-5C2D91?style=for-the-badge&logo=visual%20studio&logoColor=white)

`filetx` is a small C++ filesystem transaction library. It lets you stage directory and file operations, then apply them in order with best-effort rollback if an operation fails.

> **Important:** Rollback is not crash recovery. The library does not provide power-loss durability, atomic visibility across multiple paths, or protection from external processes changing the filesystem concurrently. Do not use it as a security boundary or as a durable database transaction system.

## Requirements and compilers

- C++17-capable compiler
- CMake 3.10 or newer
- Windows or Linux

The project can be built with:

- **GCC** (GNU C++ compiler)
- **Visual Studio** using its MSVC C++ compiler
- **Clang** (including `clang-cl` with a Visual Studio toolchain)

CMake applies MSVC-style warning options to MSVC-compatible compilers and GCC/Clang warning options to GCC and Clang.

The library uses the C++ standard library and `std::filesystem`; it has no third-party runtime dependency.

## Build

Choose a generator and compiler available on your platform. Examples from the repository root:

GCC on Linux:

```sh
cmake -S . -B build-gcc -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release
cmake --build build-gcc
```

Clang on Linux:

```sh
cmake -S . -B build-clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
cmake --build build-clang
```

Visual Studio on Windows (select a generator version installed on your machine):

```powershell
cmake -S . -B build-vs -G "Visual Studio 18 2026" -A x64
cmake --build build-vs --config Release
```

To use Clang with a Visual Studio generator, select the ClangCL toolset if it is installed:

```powershell
cmake -S . -B build-clang-cl -G "Visual Studio 18 2026" -A x64 -T ClangCL
cmake --build build-clang-cl --config Release
```

The Visual Studio generator name and toolset must match what is installed. CMake's default generator/compiler may also be used.

`BUILD_SHARED_LIBS` controls whether `filetx` is built as a shared library or a static library. It defaults to `ON`; pass `-DBUILD_SHARED_LIBS=OFF` to build a static library. For example:

```sh
cmake -S . -B build-static -DBUILD_SHARED_LIBS=OFF
cmake --build build-static
```

The library target is `filetx`, with the in-build alias `filetx::filetx`. Set `-DFILETX_BUILD_TESTS=ON` when configuring to include that optional target.

### Install the library

Choose an installation prefix and install the configured build. CMake defaults to a platform-appropriate prefix; `CMAKE_INSTALL_PREFIX` lets you choose a custom location:

```sh
cmake -S . -B build-install -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PWD/install"
cmake --build build-install --config Release
cmake --install build-install --config Release
```

On Windows PowerShell, use `-DCMAKE_INSTALL_PREFIX="${PWD}/install"`. The install includes the library binary, public headers, and CMake package files. To use it from another CMake project, set `CMAKE_PREFIX_PATH` to the installation prefix and call `find_package(filetx CONFIG REQUIRED)`.

```cmake
cmake_minimum_required(VERSION 3.8)
project(my_app LANGUAGES CXX)

find_package(filetx CONFIG REQUIRED)
add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE filetx::filetx)
```

### Using filetx as a subdirectory

Alternatively, include the source tree with `add_subdirectory`. Set `BUILD_SHARED_LIBS` before adding the library to choose its type; it defaults to `ON` (shared):

Static library:

```cmake
set(BUILD_SHARED_LIBS OFF)
add_subdirectory(external/filetx)
```

Shared library:

```cmake
set(BUILD_SHARED_LIBS ON)
add_subdirectory(external/filetx)
```

In either case, link the application to `filetx::filetx`:

```cmake
add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE filetx::filetx)
```

Linking the target supplies the public include directory and C++17 requirement. The `external/filetx` path should point to the cloned repository directory.

## Operations

Operations are staged in the order they are called. Staging does not perform the requested filesystem changes; `commit()` executes them.

| Method | Behavior |
| --- | --- |
| `createDirectory(path)` | Creates `path` and any missing parent directories. Existing directories are left in place. |
| `editFile(path, content)` | Creates or replaces a regular file with the supplied bytes. Accepts either a `std::string` or an `std::istream&`; stream input is read from its current position during commit. If a file exists at commit time, its contents are backed up for rollback. |
| `remove(path)` | Moves an existing file or directory into transaction work storage so it can be restored if a later operation fails. A missing target is a no-op. |
| `rename(path, newName)` | Renames an existing file or directory within its current parent directory. `newName` must be a name, not a path. |
| `move(path, destination)` | Moves an existing file or directory into an existing destination directory, retaining its filename. |

The paths passed to transaction operations must be absolute. For the `std::istream&` overload, keep the input stream alive and do not modify or access it concurrently until `commit()` completes; it is consumed during commit using bounded memory. Symbolic links are not supported as operation targets. Directory creation also rejects symbolic links encountered in the directory chain. Some checks are made when staging; filesystem-dependent checks are repeated or performed during commit and can fail there. `TransactionError` reports invalid requests and operation, filesystem, or rollback failures.

Example with multiple operations:

```cpp
#include <filetx/transaction.hpp>

#include <filesystem>

int main()
{
    namespace fs = std::filesystem;

    filetx::Transaction transaction;
    transaction.editFile(fs::absolute("app/settings.ini"), "mode=compact\n");
    transaction.rename(fs::absolute("app/old-name.txt"), "new-name.txt");
    transaction.remove(fs::absolute("app/obsolete-cache"));
    transaction.commit();
}
```

Ensure the parent directories and rename/move targets meet each operation's requirements when the operation is executed. Operations observe the filesystem state left by earlier staged operations.

## Commit and rollback behavior

- `commit()` applies operations in order. If an operation fails, the library attempts to undo that operation and earlier attempted operations in reverse order.
- Rollback is best-effort. If an undo operation fails, the error is reported, but the filesystem may be left partially changed and transaction work files may remain.
- A transaction can be committed only once. It becomes unavailable when `commit()` starts, even if commit fails. Committing an empty transaction reports an error.
- Commits from `Transaction` instances in the same process are serialized. Calls staging operations on one instance are protected by that instance's mutex.
- No journal or recovery API is provided. Destroying an uncommitted transaction has no effect on the requested target paths because staged operations have not run.

## Limitations and safety

- No crash-safe or power-loss durability guarantees. Files are written using ordinary filesystem and stream operations; the library does not flush filesystem metadata to stable storage.
- The complete set of changes is not atomically visible. Other observers may see intermediate state while a commit runs.
- The in-process commit mutex does not coordinate with other processes. Filesystem checks and changes can race with external writers (TOCTOU).
- Cross-device moves use recursive copy followed by source removal. A failure during this fallback can leave a partial destination or both source and destination; the library cannot always restore the original state.
- Cross-device copies do not guarantee preservation of all metadata, such as ownership, permissions, extended attributes, or hard-link relationships.

Use the library where best-effort rollback is useful and these limitations are acceptable. It is not a substitute for application-level locking or a crash-consistent storage engine.

## API documentation

The public API is documented in `include/filetx/transaction.hpp`. To generate the HTML reference locally, install Doxygen and run `doxygen Doxyfile` from the repository root. The generated documentation is written to `docs/code`.

## License

MIT. See [LICENSE](LICENSE).
