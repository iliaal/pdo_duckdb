#include "pdo_duckdb_bridge_filesystem.h"
#include "pdo_duckdb_bridge_internal.hpp"

#include "duckdb/common/error_data.hpp"
#include "duckdb/common/file_opener.hpp"
#include "duckdb/common/local_file_system.hpp"
#include "duckdb/common/path.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/common/virtual_file_system.hpp"
#include "duckdb/main/capi/capi_internal.hpp"
#include "duckdb/main/client_context.hpp"
#include "duckdb/main/client_context_state.hpp"
#include "duckdb/main/database_manager.hpp"
#include "duckdb/planner/extension_callback.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
#include "duckdb/common/memory_mapped_file.hpp"
#endif

namespace {

enum class FileKind { MISSING, REGULAR, OTHER };

struct Identity {
	FileKind kind = FileKind::MISSING;
	uint64_t device = 0;
	uint64_t file = 0;

	bool Matches(const Identity &other) const {
		return kind == FileKind::REGULAR && other.kind == FileKind::REGULAR && device == other.device &&
			   file == other.file;
	}
};

Identity identify(const std::string &path) {
#ifdef _WIN32
	pdd_bridge::require(path.size() <= static_cast<size_t>(INT_MAX),
						"Filesystem path exceeds Windows conversion limit");
	int length =
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), static_cast<int>(path.size()), nullptr, 0);
	if (!length) {
		throw std::runtime_error("Cannot decode database filesystem path");
	}
	std::wstring wide(static_cast<size_t>(length), L'\0');
	if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), static_cast<int>(path.size()), &wide[0],
							 length)) {
		throw std::runtime_error("Cannot decode database filesystem path");
	}
	HANDLE handle = CreateFileW(wide.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
								OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		DWORD error = GetLastError();
		if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
			return {};
		}
		throw std::runtime_error("Cannot inspect database filesystem identity (Windows error " + std::to_string(error) +
								 ")");
	}
	BY_HANDLE_FILE_INFORMATION info;
	BOOL success = GetFileInformationByHandle(handle, &info);
	DWORD error = success ? ERROR_SUCCESS : GetLastError();
	CloseHandle(handle);
	if (!success) {
		throw std::runtime_error("Cannot inspect database filesystem identity (Windows error " + std::to_string(error) +
								 ")");
	}
	if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
		return {FileKind::OTHER, 0, 0};
	}
	return {FileKind::REGULAR, info.dwVolumeSerialNumber,
			(static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow};
#else
	struct stat info;
	if (stat(path.c_str(), &info) != 0) {
		if (errno == ENOENT || errno == ENOTDIR) {
			return {};
		}
		throw std::runtime_error("Cannot inspect database filesystem identity: " + std::string(std::strerror(errno)));
	}
	if (!S_ISREG(info.st_mode)) {
		return {FileKind::OTHER, 0, 0};
	}
	return {FileKind::REGULAR, static_cast<uint64_t>(info.st_dev), static_cast<uint64_t>(info.st_ino)};
#endif
}

class Owner;
struct QueryToken {};

struct PendingReference {
	const Owner *owner;
	std::shared_ptr<const QueryToken> query;
};

struct Entry {
	std::string path;
	Identity identity;
	std::vector<const Owner *> owners;
	std::vector<PendingReference> pending;
	// Set once an owner reports the path as an attached database; only those entries refuse replacement.
	bool database = false;

	bool HasOwner(const Owner *owner) const { return std::find(owners.begin(), owners.end(), owner) != owners.end(); }
	void AddOwner(const Owner *owner) {
		if (!HasOwner(owner)) {
			owners.push_back(owner);
		}
	}
	bool HasPending(const Owner *owner, const std::shared_ptr<const QueryToken> &query) const {
		return std::any_of(pending.begin(), pending.end(), [&](const PendingReference &reference) {
			return reference.owner == owner && reference.query == query;
		});
	}
	void AddReference(const Owner *owner, const std::shared_ptr<const QueryToken> &query) {
		if (identity.kind == FileKind::REGULAR) {
			AddOwner(owner);
		} else if (!HasPending(owner, query)) {
			pending.push_back({owner, query});
		}
	}
	bool IsUnused() const { return owners.empty() && pending.empty(); }
	void Capture(const Identity &observed) {
		for (const auto &reference : pending) {
			AddOwner(reference.owner);
		}
		identity = observed;
		pending.clear();
	}
};

class Registry {
  public:
	void Validate(const std::string &path) {
		std::lock_guard<std::mutex> lock(mutex);
		DropStale([&](const Entry &entry) { return entry.path == path; });
	}

	std::string Canonicalize(const Owner *owner, const std::string &path,
							 const std::shared_ptr<const QueryToken> &query) {
		std::lock_guard<std::mutex> lock(mutex);
		CapturePending(nullptr);
		auto identity = identify(path);
		DropStale([&](const Entry &entry) { return entry.path == path || entry.identity.Matches(identity); });
		for (auto &entry : entries) {
			if (entry.path == path || entry.identity.Matches(identity)) {
				entry.AddReference(owner, query);
				return entry.path;
			}
		}
		if (identity.kind == FileKind::OTHER) {
			return path;
		}
		Entry entry = {path, identity, {}, {}};
		entry.AddReference(owner, query);
		entries.push_back(std::move(entry));
		return path;
	}

	void Refresh(const Owner *owner) {
		std::lock_guard<std::mutex> lock(mutex);
		CapturePending(owner);
	}

	void MarkDatabases(const Owner *owner, const std::vector<std::string> &paths) {
		std::lock_guard<std::mutex> lock(mutex);
		CapturePending(owner);
		for (auto &entry : entries) {
			if (!entry.database && entry.HasOwner(owner) &&
				std::find(paths.begin(), paths.end(), entry.path) != paths.end()) {
				entry.database = true;
			}
		}
	}

	void Remove(const Owner *owner) {
		std::lock_guard<std::mutex> lock(mutex);
		for (auto &entry : entries) {
			entry.owners.erase(std::remove(entry.owners.begin(), entry.owners.end(), owner), entry.owners.end());
			entry.pending.erase(
				std::remove_if(entry.pending.begin(), entry.pending.end(),
							   [&](const PendingReference &reference) { return reference.owner == owner; }),
				entry.pending.end());
		}
		RemoveUnused();
	}

	void Complete(const Owner *owner, const std::shared_ptr<const QueryToken> &query, bool failed) {
		std::lock_guard<std::mutex> lock(mutex);
		for (auto &entry : entries) {
			if (!entry.HasPending(owner, query)) {
				continue;
			}
			try {
				auto identity = identify(entry.path);
				if (identity.kind == FileKind::REGULAR) {
					entry.Capture(identity);
				} else if (identity.kind == FileKind::MISSING && failed) {
					entry.pending.erase(std::remove_if(entry.pending.begin(), entry.pending.end(),
													   [&](const PendingReference &reference) {
														   return reference.owner == owner && reference.query == query;
													   }),
										entry.pending.end());
				}
			} catch (...) {
				// Sampling uncertainty keeps the reference pending, independently of the SQL outcome.
			}
		}
		RemoveUnused();
	}

  private:
	// DuckDB 2.0.1 also canonicalizes COPY targets and extension files. Their samples are not databases, so a
	// replaced one is dropped and sampled again instead of refusing the path.
	template <typename Selected>
	void DropStale(Selected selected) {
		for (auto it = entries.begin(); it != entries.end();) {
			if (!selected(*it) || it->identity.kind != FileKind::REGULAR || it->identity.Matches(identify(it->path))) {
				++it;
			} else if (it->database) {
				throw std::runtime_error(
					"Database path was replaced or unlinked; close its filesystem owners before reopening");
			} else {
				it = entries.erase(it);
			}
		}
	}

	void CapturePending(const Owner *owner) {
		for (auto &entry : entries) {
			if (entry.identity.kind == FileKind::MISSING &&
				(!owner || std::any_of(entry.pending.begin(), entry.pending.end(),
									   [&](const PendingReference &reference) { return reference.owner == owner; }))) {
				auto identity = identify(entry.path);
				if (identity.kind == FileKind::REGULAR) {
					entry.Capture(identity);
				}
			}
		}
	}
	void RemoveUnused() {
		entries.erase(
			std::remove_if(entries.begin(), entries.end(), [](const Entry &entry) { return entry.IsUnused(); }),
			entries.end());
	}

	std::mutex mutex;
	std::vector<Entry> entries;
};

std::shared_ptr<Registry> shared_registry() {
	static std::mutex mutex;
	static std::weak_ptr<Registry> weak;
	std::lock_guard<std::mutex> lock(mutex);
	auto registry = weak.lock();
	if (!registry) {
		registry = std::make_shared<Registry>();
		weak = registry;
	}
	return registry;
}

class Owner {
  public:
	Owner() : registry(shared_registry()) {}
	~Owner() { registry->Remove(this); }
	Owner(const Owner &) = delete;
	Owner &operator=(const Owner &) = delete;
	std::string Canonicalize(const std::string &path, const std::shared_ptr<const QueryToken> &query) {
		return registry->Canonicalize(this, path, query);
	}
	void Validate(const std::string &path) { registry->Validate(path); }
	void Refresh() { registry->Refresh(this); }
	void MarkDatabases(const std::vector<std::string> &paths) { registry->MarkDatabases(this, paths); }
	void Complete(const std::shared_ptr<const QueryToken> &query, bool failed) {
		registry->Complete(this, query, failed);
	}

  private:
	std::shared_ptr<Registry> registry;
};

class CaptureCreatedFiles final : public duckdb::ClientContextState {
  public:
	explicit CaptureCreatedFiles(std::weak_ptr<Owner> owner_p) : owner(std::move(owner_p)) {}
	void QueryBegin(duckdb::ClientContext &) override {
		std::lock_guard<std::mutex> lock(mutex);
		active = true;
		query.reset();
	}
	std::shared_ptr<const QueryToken> ActiveQuery() {
		std::lock_guard<std::mutex> lock(mutex);
		if (active && !query) {
			query = std::make_shared<QueryToken>();
		}
		return query;
	}
	void QueryEnd(duckdb::ClientContext &context, duckdb::optional_ptr<duckdb::ErrorData> error) noexcept override {
		try {
			std::shared_ptr<const QueryToken> completed;
			{
				std::lock_guard<std::mutex> lock(mutex);
				active = false;
				completed.swap(query);
			}
			if (auto current = owner.lock()) {
				if (completed) {
					current->Complete(completed, error && error->HasError());
				}
				// Read outside the registry lock so the registry never waits on the database manager.
				current->MarkDatabases(duckdb::DatabaseManager::Get(context).GetAttachedDatabasePaths());
			}
		} catch (...) {
			// QueryEnd follows commit. Keep the sample pending; the next canonicalization retries before opening.
		}
	}

  private:
	std::weak_ptr<Owner> owner;
	std::mutex mutex;
	std::shared_ptr<const QueryToken> query;
	bool active = false;
};

using Roots = std::vector<std::string>;

#ifdef _WIN32
class BasedirFileSystem final : public duckdb::LocalFileSystem {
  public:
	void Restrict(Roots) {}
};
#else
// Where a path led when it was looked up, and a name that keeps leading there. O_PATH neither blocks nor changes the
// file, and closing it keeps the process's fcntl locks, which closing an ordinary descriptor would drop. Without
// O_PATH or /proc the name is the resolved path, which can still be replaced between the check and its use.
struct Pin {
	Pin() = default;
	// Delegating makes the object complete first, so the destructor closes the descriptor if an allocation throws.
	explicit Pin(const std::string &path) : Pin() {
#ifdef O_PATH
		descriptor = open(path.c_str(), O_PATH | O_CLOEXEC);
		if (descriptor < 0) {
			error = errno;
			return;
		}
		char link[PATH_MAX];
		name = "/proc/self/fd/" + std::to_string(descriptor);
		auto length = readlink(name.c_str(), link, sizeof(link));
		if (length > 0 && static_cast<size_t>(length) < sizeof(link)) {
			target.assign(link, static_cast<size_t>(length));
			return;
		}
#endif
		std::unique_ptr<char, decltype(&std::free)> resolved(realpath(path.c_str(), nullptr), &std::free);
		if (!resolved) {
			error = errno;
			return;
		}
		name = target = resolved.get();
	}
	~Pin() {
		if (descriptor >= 0) {
			close(descriptor);
		}
	}
	Pin(const Pin &) = delete;
	Pin &operator=(const Pin &) = delete;

	int descriptor = -1;
	int error = 0;
	std::string name;
	std::string target;
};

// Applies open_basedir to every file DuckDB opens, creates, renames or removes, at that moment. DuckDB runs these on
// its own threads, so the resolved directories are kept here instead of being read from PHP.
class BasedirFileSystem final : public duckdb::LocalFileSystem {
  public:
	void Restrict(Roots roots) { std::atomic_store(&allowed, std::make_shared<const Roots>(std::move(roots))); }

	duckdb::unique_ptr<duckdb::FileHandle> OpenFile(const std::string &path, duckdb::FileOpenFlags flags,
													duckdb::optional_ptr<duckdb::FileOpener> opener) override {
		if (IsEngineMetadata(path, flags, !opener)) {
			return duckdb::LocalFileSystem::OpenFile(path, flags, opener);
		}
		return Open(path, flags, opener, [&](const std::string &name, const duckdb::FileOpenFlags &how) {
			return duckdb::LocalFileSystem::OpenFile(name, how, opener);
		});
	}
#if PDO_DUCKDB_BRIDGE_ENGINE_MAJOR >= 2
	duckdb::unique_ptr<duckdb::MemoryMappedFile>
	MemoryMapFile(const duckdb::OpenFileInfo &file, duckdb::FileOpenFlags flags, const duckdb::MMapOptions &options,
				  duckdb::optional_ptr<duckdb::FileOpener> opener) override {
		// Mapping ignores the exclusive flags, so it could create a file through a link: map existing files only.
		if (std::atomic_load(&allowed)) {
			flags = {flags.GetFlagsInternal() & ~duckdb::FileOpenFlags::FILE_FLAGS_FILE_CREATE, flags.Lock(),
					 flags.Compression()};
		}
		return Open(file.path, flags, opener, [&](const std::string &name, const duckdb::FileOpenFlags &how) {
			return duckdb::LocalFileSystem::MemoryMapFile(name, how, options, opener);
		});
	}
#endif
	void MoveFile(const std::string &source, const std::string &target,
				  duckdb::optional_ptr<duckdb::FileOpener> opener) override {
		InParent(source, opener, [&](const std::string &from) {
			InParent(target, opener,
					 [&](const std::string &to) { duckdb::LocalFileSystem::MoveFile(from, to, opener); });
		});
	}
	void RemoveFile(const std::string &path, duckdb::optional_ptr<duckdb::FileOpener> opener) override {
		InParent(path, opener, [&](const std::string &name) { duckdb::LocalFileSystem::RemoveFile(name, opener); });
	}

  private:
	// Files DuckDB reads for itself: it sizes its memory and thread limits and names the holder of a conflicting lock
	// without an opener, and lists the installed extensions under a read lock. SQL can spell any of these names, but
	// its readers always have an opener and never lock. Databases are opened for parallel access.
	static bool IsEngineMetadata(const std::string &path, duckdb::FileOpenFlags flags, bool internal) {
		auto ends = [&](const char *suffix) { return duckdb::StringUtil::EndsWith(path, suffix); };
		if (flags.OpenForWriting() || flags.RequireParallelAccess()) {
			return false;
		}
		if (ends(".duckdb_extension.info")) {
			return flags.Lock() == duckdb::FileLockType::READ_LOCK;
		}
		return internal && (path == "/proc/self/cgroup" || path.rfind("/sys/fs/cgroup/", 0) == 0 ||
							(path.rfind("/proc/", 0) == 0 && (ends("/cmdline") || ends("/loginuid"))));
	}

	static void Check(const Roots &roots, const Pin &pin, const std::string &path) {
		if (pin.error) {
			throw duckdb::IOException({{"errno", std::to_string(pin.error)}},
									  "Cannot open file \"" + path + "\": " + std::strerror(pin.error));
		}
		if (std::none_of(roots.begin(), roots.end(), [&](const std::string &root) {
				return pin.target.compare(0, root.size(), root) == 0 &&
					   (pin.target.size() == root.size() || pin.target[root.size()] == '/');
			})) {
			throw duckdb::PermissionException("Cannot access file \"" + path + "\": open_basedir prohibits it");
		}
	}

	// Runs an operation on a pinned name, but reports its errors with the path the caller knows.
	template <class Operation>
	static auto Named(const std::string &name, const std::string &path, Operation operation) -> decltype(operation()) {
		try {
			return operation();
		} catch (const duckdb::IOException &exception) {
			duckdb::ErrorData error(exception);
			throw duckdb::IOException(error.ExtraInfo(),
									  duckdb::StringUtil::Replace(error.RawMessage(), name, path));
		}
	}

	// A new, renamed or removed directory entry never follows a link in its own name, so its directory decides.
	template <class Operation>
	auto InParent(const std::string &requested, duckdb::optional_ptr<duckdb::FileOpener> opener, Operation operation)
		-> decltype(operation(requested)) {
		auto roots = std::atomic_load(&allowed);
		if (!roots) {
			return operation(requested);
		}
		auto path = ExpandPath(requested, opener);
		auto base = path.rfind('/') + 1;
		Pin parent(base ? path.substr(0, base) : ".");
		Check(*roots, parent, path);
		auto name = parent.name + "/" + path.substr(base);
		return Named(name, path, [&] { return operation(name); });
	}

	template <class Operation>
	auto Open(const std::string &requested, const duckdb::FileOpenFlags &flags,
			  duckdb::optional_ptr<duckdb::FileOpener> opener, Operation open) -> decltype(open(requested, flags)) {
		auto roots = std::atomic_load(&allowed);
		if (!roots) {
			return open(requested, flags);
		}
		auto path = ExpandPath(requested, opener);
		auto opened = [&](const std::string &name, const duckdb::FileOpenFlags &how) {
			auto handle = open(name, how);
			if (handle) {
				handle->path = path;
				handle->flags = flags;
			}
			return handle;
		};
		const bool creates = flags.CreateFileIfNotExists() || flags.OverwriteExistingFile();
		// The second round opens a file that was created meanwhile. A link that leads nowhere fails both.
		for (int attempt = 0; attempt < 2; attempt++) {
			Pin file(path);
			if (file.error == ENOENT && flags.ReturnNullIfNotExists()) {
				return nullptr;
			}
			if (file.error != ENOENT || !creates) {
				Check(*roots, file, path);
				return Named(file.name, path, [&] { return opened(file.name, flags); });
			}
			auto create = flags;
			create |= duckdb::FileOpenFlags(duckdb::FileOpenFlags::FILE_FLAGS_EXCLUSIVE_CREATE |
											duckdb::FileOpenFlags::FILE_FLAGS_NULL_IF_EXISTS);
			if (auto handle = InParent(path, opener, [&](const std::string &name) { return opened(name, create); })) {
				return handle;
			}
		}
		throw duckdb::PermissionException("Cannot access file \"" + path +
										  "\": open_basedir prohibits creating it through a link");
	}

	std::shared_ptr<const Roots> allowed;
};
#endif

class IdentityFileSystem final : public duckdb::VirtualFileSystem {
  public:
	explicit IdentityFileSystem(std::shared_ptr<Owner> owner_p)
		: duckdb::VirtualFileSystem(duckdb::make_uniq<BasedirFileSystem>()), owner(std::move(owner_p)),
		  local(static_cast<BasedirFileSystem &>(GetDefaultFileSystem())) {}
	void Restrict(const char *roots) {
		Roots parsed;
		for (; *roots; roots += std::strlen(roots) + 1) {
			parsed.emplace_back(roots);
			if (parsed.back().back() == '/') {
				parsed.back().pop_back();
			}
		}
		local.Restrict(std::move(parsed));
	}
	std::string CanonicalizePath(const std::string &path, duckdb::optional_ptr<duckdb::FileOpener> opener) override {
		auto canonical = duckdb::VirtualFileSystem::CanonicalizePath(path, opener);
		auto expanded = duckdb::FileSystem::ExpandPath(path, opener);
		auto parsed = duckdb::Path::FromString(expanded);
		if (!parsed.IsLocal() || parsed.HasScheme()) {
			return canonical;
		}
		duckdb::LocalFileSystem local;
		auto absolute = local.MakePathAbsolute(expanded, opener);
		owner->Validate(duckdb::FileSystem::CanonicalizePath(absolute, opener));
		std::shared_ptr<const QueryToken> query;
		if (auto context = duckdb::FileOpener::TryGetClientContext(opener)) {
			if (auto state = context->registered_state->Get<CaptureCreatedFiles>("pdo_duckdb_filesystem_identity")) {
				query = state->ActiveQuery();
			}
		}
		return owner->Canonicalize(canonical, query);
	}
	void Refresh(duckdb::DatabaseInstance &db) {
		owner->Refresh();
		owner->MarkDatabases(duckdb::DatabaseManager::Get(db).GetAttachedDatabasePaths());
	}

  private:
	std::shared_ptr<Owner> owner;
	BasedirFileSystem &local;
};

class RegisterCapture final : public duckdb::ExtensionCallback {
  public:
	explicit RegisterCapture(std::weak_ptr<Owner> owner_p) : owner(std::move(owner_p)) {}
	void OnConnectionOpened(duckdb::ClientContext &context) override {
		context.registered_state->Insert("pdo_duckdb_filesystem_identity",
										 duckdb::make_shared_ptr<CaptureCreatedFiles>(owner));
	}

  private:
	std::weak_ptr<Owner> owner;
};

} // namespace

extern "C" pdd_bridge_status pdd_bridge_filesystem_install(duckdb_config handle, const char *roots,
														   pdd_bridge_error *error) {
	return pdd_bridge::guard(error, [&] {
		pdd_bridge::require(handle != nullptr, "Config must not be NULL");
		// The matching v1 C API represents duckdb_config as DBConfig *.
		auto &config = *reinterpret_cast<duckdb::DBConfig *>(handle);
		if (dynamic_cast<IdentityFileSystem *>(config.file_system.get())) {
			return;
		}
		pdd_bridge::require(!config.file_system, "Cannot replace a configured DuckDB filesystem");
		auto owner = std::make_shared<Owner>();
		auto filesystem = duckdb::make_uniq<IdentityFileSystem>(owner);
		if (roots) {
			filesystem->Restrict(roots);
		}
		duckdb::ExtensionCallback::Register(config, duckdb::make_shared_ptr<RegisterCapture>(owner));
		config.file_system = std::move(filesystem);
	});
}

extern "C" pdd_bridge_status pdd_bridge_filesystem_refresh(duckdb_database handle, const char *roots,
														   pdd_bridge_error *error) {
	return pdd_bridge::guard(error, [&] {
		pdd_bridge::require(handle != nullptr, "Database must not be NULL");
		// DatabaseWrapper is the matching v1 C API's actual owning database representation.
		auto &wrapper = *reinterpret_cast<duckdb::DatabaseWrapper *>(handle);
		pdd_bridge::require(wrapper.database && wrapper.database->instance, "Database wrapper is empty");
		auto &config = duckdb::DBConfig::GetConfig(*wrapper.database->instance);
		auto filesystem = dynamic_cast<IdentityFileSystem *>(config.file_system.get());
		pdd_bridge::require(filesystem != nullptr, "Database has no PDO filesystem identity guard");
		if (roots) {
			filesystem->Restrict(roots);
		}
		filesystem->Refresh(*wrapper.database->instance);
	});
}
