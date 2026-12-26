// ibuild_trace: minimal strace-like tracer focused on file read/write tracking
// Linux x86_64 only
#include <sys/ptrace.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/user.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <limits.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>

#if !defined(__linux__) || !defined(__x86_64__)
#error "ibuild trace currently requires Linux x86_64 ptrace/syscall ABI"
#endif

#ifndef PTRACE_O_EXITKILL
#define PTRACE_O_EXITKILL 0
#endif

#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <set>
#include <iostream>
#include <sstream>
#include <fstream>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <chrono>
#include "compiler_args.h"
#include "trace.h"

// ---------- Simple JSON writer ----------
namespace json {
static std::string escape(const std::string &s) {
	std::string out;
	out.reserve(s.size() + 8);
	for (unsigned char c : s) {
		switch (c) {
			case '\"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20) {
					char buf[7];
					snprintf(buf, sizeof(buf), "\\u%04x", c);
					out += buf;
				} else {
					out.push_back(static_cast<char>(c));
				}
		}
	}
	return out;
}

static void write_string(std::ostream &os, const std::string &s) {
	os << '\"' << escape(s) << '\"';
}

static void write_array(std::ostream &os, const std::vector<std::string> &arr) {
	os << '[';
	for (size_t i = 0; i < arr.size(); ++i) {
		if (i) os << ',';
		write_string(os, arr[i]);
	}
	os << ']';
}

static void write_array(std::ostream &os, const std::set<std::string> &arr) {
	os << '[';
	bool first = true;
	for (const auto &s : arr) {
		if (!first) os << ',';
		first = false;
		write_string(os, s);
	}
	os << ']';
}
} // namespace json

// ---------- Helpers ----------
static std::string readlink_path(const std::string &path) {
	char buf[PATH_MAX];
	ssize_t n = ::readlink(path.c_str(), buf, sizeof(buf) - 1);
	if (n < 0) return {};
	buf[n] = '\0';
	return std::string(buf);
}

static std::string get_cwd_of(pid_t pid) {
	std::string link = "/proc/" + std::to_string(pid) + "/cwd";
	return readlink_path(link);
}

static std::string get_exe_of(pid_t pid) {
	std::string link = "/proc/" + std::to_string(pid) + "/exe";
	return readlink_path(link);
}

static bool path_looks_file(const std::string &p) {
	// crude filter to avoid pipes/sockets
	if (p.empty()) return false;
	if (p.rfind("socket:", 0) == 0) return false;
	if (p.rfind("pipe:", 0) == 0) return false;
	if (p.rfind("anon_inode:", 0) == 0) return false;
	if (p.rfind("memfd:", 0) == 0) return false;
	// allow absolute paths and relative paths
	return true;
}

static std::string strip_deleted_suffix(const std::string &p) {
	const std::string suf = " (deleted)";
	if (p.size() >= suf.size() && p.compare(p.size() - suf.size(), suf.size(), suf) == 0) {
		return p.substr(0, p.size() - suf.size());
	}
	return p;
}

static std::string basename_of(const std::string &p) {
	auto pos = p.find_last_of('/');
	if (pos == std::string::npos) return p;
	if (pos + 1 >= p.size()) return std::string();
	return p.substr(pos + 1);
}

static bool is_version_suffix(const std::string &s) {
	if (s.empty()) return false;
	for (char c : s) {
		if (!std::isdigit(static_cast<unsigned char>(c)) && c != '.') return false;
	}
	return true;
}

static bool ends_with(const std::string &s, const std::string &suffix) {
	return s.size() >= suffix.size() &&
	       s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

static bool has_compiler_driver_suffix(const std::string &base) {
	static const char *const stems[] = {
		"gcc", "g++", "clang", "clang++", "clang-cl", "cc", "c++", "ccec", "bisheng", "icx", "icpx"
	};
	for (const char *stem : stems) {
		const std::string s(stem);
		if (base == s || ends_with(base, "-" + s)) return true;
	}
	return false;
}

static bool is_compiler_driver_name(const std::string &name) {
	std::string base = basename_of(name);
	if (base.empty()) return false;
	base = strip_deleted_suffix(base);

	if (has_compiler_driver_suffix(base)) return true;

	const size_t dash = base.find_last_of('-');
	if (dash != std::string::npos && dash + 1 < base.size()) {
		const std::string suffix = base.substr(dash + 1);
		if (is_version_suffix(suffix)) {
			base.resize(dash);
			return has_compiler_driver_suffix(base);
		}
	}

	return false;
}

static std::string tool_basename(const std::string &exe) {
	std::string base = basename_of(exe);
	const auto dash = base.rfind('-');
	if (dash != std::string::npos && is_version_suffix(base.substr(dash + 1)))
		base.resize(dash);
	return base;
}

// Generators have output options, grammar directives and defaults that can
// interact. Attribute observed files (including helper I/O) to the driver.
static std::string generator_kind(const std::string &name) {
	const auto base = tool_basename(name);
	if (base == "flex" || base == "flex++" || base == "lex") return "flex";
	if (base == "bison" || base == "yacc" || base == "byacc") return "bison";
	if (base == "windres" || ends_with(base, "-windres")) return "windres";
	static const std::set<std::string> tools = {
		"cat", "m4", "re2c", "gperf", "protoc", "swig", "moc", "uic", "rcc",
		"glib-compile-resources", "glib-genmarshal", "msgfmt", "rpcgen"
	};
	return tools.count(base) ? base : std::string();
}

static bool executable_basename_is(const std::string &exe, const std::string &name) {
	const std::string base = tool_basename(exe);
	return base == name || ends_with(base, "-" + name);
}

static bool is_ar_executable_name(const std::string &exe) {
	return executable_basename_is(exe, "ar");
}

static bool is_ranlib_executable_name(const std::string &exe) {
	return executable_basename_is(exe, "ranlib");
}

static bool is_objcopy_executable_name(const std::string &exe) {
	return executable_basename_is(exe, "objcopy");
}

static bool is_strip_executable_name(const std::string &exe) {
	return executable_basename_is(exe, "strip");
}

static bool is_as_executable_name(const std::string &exe) {
	return executable_basename_is(exe, "as");
}

static bool is_ld_executable_name(const std::string &exe) {
	const std::string base = tool_basename(exe);
	return executable_basename_is(exe, "ld") ||
	       base == "ld.bfd" || ends_with(base, "-ld.bfd") ||
	       base == "ld.gold" || ends_with(base, "-ld.gold") ||
	       base == "ld.lld" || ends_with(base, "-ld.lld");
}

static bool is_elfedit_executable_name(const std::string &exe) {
	return executable_basename_is(exe, "elfedit");
}

// Global options
static bool g_include_environ = true; // toggled by --no-environ

// Ignore noisy paths from READ_FILES/WRITE_FILES
static bool should_ignore_path(const std::string &path) {
	// Filter common device files; they are not real dependencies/outputs
	if (path.rfind("/dev/", 0) == 0) return true; // /dev/stdin, /dev/stdout, /dev/null, /dev/pts/*, etc.
	// Skip directories
	struct stat st{};
	if (::stat(path.c_str(), &st) == 0) {
		if (S_ISDIR(st.st_mode)) return true;
	}
	return false;
}

// ---------- Environment baseline and diff ----------
extern char **environ;
static std::unordered_map<std::string, std::string> g_env_baseline;

static void load_env_baseline() {
	g_env_baseline.clear();
	if (!environ) return;
	for (char **e = environ; *e; ++e) {
		const char *entry = *e;
		const char *eq = std::strchr(entry, '=');
		if (!eq) continue;
		std::string key(entry, eq - entry);
		std::string val(eq + 1);
		g_env_baseline[key] = val;
	}
}

static std::unordered_map<std::string, std::string> vector_env_to_map(const std::vector<std::string> &envv) {
	std::unordered_map<std::string, std::string> m;
	for (const std::string &line : envv) {
		auto pos = line.find('=');
		if (pos == std::string::npos) continue;
		std::string k = line.substr(0, pos);
		std::string v = line.substr(pos + 1);
		m[k] = v;
	}
	return m;
}

static void compute_env_delta(const std::unordered_map<std::string, std::string> &cur,
                              const std::unordered_map<std::string, std::string> &base,
                              std::vector<std::string> &added,      // K=V
                              std::vector<std::string> &removed,    // K
                              std::vector<std::string> &changed) {  // K=V (new)
	added.clear(); removed.clear(); changed.clear();
	auto should_ignore_key = [](const std::string &k) -> bool {
		// Keys that often vary and are not useful to record
		if (k == "PWD") return true;
		return false;
	};
	for (const auto &kv : cur) {
		const std::string &k = kv.first;
		if (should_ignore_key(k)) continue;
		auto it = base.find(k);
		if (it == base.end()) {
			added.push_back(k + "=" + kv.second);
		} else if (it->second != kv.second) {
			changed.push_back(k + "=" + kv.second);
		}
	}
	for (const auto &kv : base) {
		const std::string &k = kv.first;
		if (should_ignore_key(k)) continue;
		if (cur.find(k) == cur.end()) {
			removed.push_back(k);
		}
	}
	std::sort(added.begin(), added.end());
	std::sort(removed.begin(), removed.end());
	std::sort(changed.begin(), changed.end());
}

// Read a null-terminated string from tracee memory safely
static std::string read_string_from_tracee(pid_t pid, unsigned long addr, size_t max_len = 1 << 16) {
	std::string result;
	result.reserve(64);
	union {
		long val;
		unsigned char bytes[sizeof(long)];
	} data;
	for (size_t i = 0; i < max_len; i += sizeof(long)) {
		errno = 0;
		data.val = ptrace(PTRACE_PEEKDATA, pid, addr + i, nullptr);
		if (data.val == -1 && errno != 0) {
			break;
		}
		for (size_t j = 0; j < sizeof(long); ++j) {
			unsigned char c = data.bytes[j];
			if (c == 0) {
				return result;
			}
			result.push_back(static_cast<char>(c));
			if (result.size() >= max_len) return result;
		}
	}
	return result;
}

// Read array of char* (like argv/envp) from tracee memory
static std::vector<std::string> read_string_array_from_tracee(pid_t pid, unsigned long addr, size_t max_items = 4096) {
	std::vector<std::string> out;
	out.reserve(8);
	for (size_t i = 0; i < max_items; ++i) {
		errno = 0;
		unsigned long ptr = static_cast<unsigned long>(ptrace(PTRACE_PEEKDATA, pid, addr + i * sizeof(unsigned long), nullptr));
		if (ptr == static_cast<unsigned long>(-1) && errno != 0) {
			break;
		}
		if (ptr == 0) break;
		out.push_back(read_string_from_tracee(pid, ptr));
	}
	return out;
}

// ---------- Tracing structures ----------
struct ProcessInfo {
	pid_t pid = -1;
	pid_t parent_pid = -1;
	pid_t group_pid = -1; // driver responsible for child processes
	bool generator = false;
	bool compiler_launcher = false;
	std::string stdin_path, stdout_path;
	std::string exe; // resolved post-exec via /proc/pid/exe
	std::vector<std::string> command; // argv at execve
	std::vector<std::string> env; // envp at execve (kept for compatibility; typically empty when diffs enabled)
	std::string command_kind = "process";
	// Environment deltas vs baseline
	std::vector<std::string> env_added;   // "K=V"
	std::vector<std::string> env_removed; // "K"
	std::vector<std::string> env_changed; // "K=V" (new)
	std::string cwd; // captured early
	size_t exec_order = 0;
	unsigned long long exec_ts_ms = 0; // epoch ms when exec completed

	std::unordered_map<int, std::string> fd_to_path;
	std::set<std::string> read_files;
	std::set<std::string> write_files;

	// Temporary storage for open/openat pending path
	std::string pending_open_path;
	// Temporary storage for rename destination
	std::string pending_rename_src, pending_rename_dst;
};

struct SysState {
	bool in_syscall = false;
	long syscall_nr = -1;
};

static bool is_semantic_command_kind(const std::string &kind) {
	return kind == "compile" || kind == "compile-internal" ||
	       kind == "archive" || kind == "ranlib" ||
	       kind == "objcopy" || kind == "strip" ||
	       kind == "assemble" || kind == "link" || kind == "elfedit";
}

// x86_64 syscall argument accessors
unsigned long arg_reg_1(const user_regs_struct &r) { return r.rdi; }
unsigned long arg_reg_2(const user_regs_struct &r) { return r.rsi; }
unsigned long arg_reg_3(const user_regs_struct &r) { return r.rdx; }
unsigned long arg_reg_4(const user_regs_struct &r) { return r.r10; }
unsigned long arg_reg_5(const user_regs_struct &r) { return r.r8; }
unsigned long arg_reg_6(const user_regs_struct &r) { return r.r9; }

// syscall numbers (x86_64)
enum : long {
	SYS_read = 0,
	SYS_write = 1,
	SYS_open = 2,
	SYS_close = 3,
	SYS_stat = 4,
	SYS_fstat = 5,
	SYS_lstat = 6,
	SYS_ioctl = 16,
	SYS_pread64 = 17,
	SYS_pwrite64 = 18,
	SYS_readv = 19,
	SYS_writev = 20,
	SYS_dup = 32,
	SYS_dup2 = 33,
	SYS_sendfile = 40,
	SYS_execve = 59,
	SYS_rename = 82,
	SYS_link = 86,
	SYS_unlink = 87,
	SYS_symlink = 88,
	SYS_openat = 257,
	SYS_unlinkat = 263,
	SYS_renameat = 264,
	SYS_linkat = 265,
	SYS_symlinkat = 266,
	SYS_splice = 275,
	SYS_preadv = 295,
	SYS_pwritev = 296,
	SYS_dup3 = 292,
	SYS_renameat2 = 316,
	SYS_copy_file_range = 326,
};

static bool is_read_sys(long nr) {
	return nr == SYS_read || nr == SYS_pread64 || nr == SYS_readv || nr == SYS_preadv;
}
static bool is_write_sys(long nr) {
	return nr == SYS_write || nr == SYS_pwrite64 || nr == SYS_writev || nr == SYS_pwritev;
}

static std::string resolve_fd_path(pid_t pid, int fd) {
	if (fd < 0) return {};
	std::string link = "/proc/" + std::to_string(pid) + "/fd/" + std::to_string(fd);
	std::string p = readlink_path(link);
	if (p.empty()) return {};
	return strip_deleted_suffix(p);
}

static void record_fd_rw(ProcessInfo &pi, int fd, bool is_write) {
	std::string path;
	auto it = pi.fd_to_path.find(fd);
	if (it != pi.fd_to_path.end()) {
		path = it->second;
	} else {
		path = resolve_fd_path(pi.pid, fd);
		if (!path.empty()) {
			pi.fd_to_path[fd] = path;
		}
	}
	if (path.empty() || !path_looks_file(path)) return;
	if (should_ignore_path(path)) return;
	if (pi.generator && fd == STDERR_FILENO && is_write) return;
	if (is_write) {
		pi.write_files.insert(path);
	} else {
		pi.read_files.insert(path);
	}
}

static void handle_open_entry(ProcessInfo &pi, long sys_nr, const user_regs_struct &regs) {
	if (sys_nr == SYS_open) {
		unsigned long filename = arg_reg_1(regs);
		pi.pending_open_path = read_string_from_tracee(pi.pid, filename);
	} else if (sys_nr == SYS_openat) {
		unsigned long filename = arg_reg_2(regs);
		pi.pending_open_path = read_string_from_tracee(pi.pid, filename);
	} else {
		pi.pending_open_path.clear();
	}
}

static void handle_open_exit(ProcessInfo &pi, const user_regs_struct &regs) {
	if (pi.pending_open_path.empty()) return;
	long ret = static_cast<long>(regs.rax);
	if (ret >= 0) {
		int fd = static_cast<int>(ret);
		std::string path = resolve_fd_path(pi.pid, fd);
		if (path.empty()) path = pi.pending_open_path;
		pi.fd_to_path[fd] = path;
	}
	pi.pending_open_path.clear();
}

static bool is_rename_or_unlink(long nr) {
	return nr == SYS_rename || nr == SYS_renameat || nr == SYS_renameat2 ||
	       nr == SYS_unlink || nr == SYS_unlinkat;
}

static std::string path_at(pid_t pid, int fd, unsigned long address) {
	const auto name = read_string_from_tracee(pid, address);
	if (name.empty() || name[0] == '/') return name;
	const auto base = fd == AT_FDCWD ? get_cwd_of(pid) : resolve_fd_path(pid, fd);
	return base.empty() ? name : base + "/" + name;
}

static void handle_copy_exit(ProcessInfo &pi, long nr, const user_regs_struct &regs) {
	if (static_cast<long>(regs.rax) < 0) return;
	int in, out;
	if (nr == SYS_copy_file_range || nr == SYS_splice) {
		in = arg_reg_1(regs);
		out = arg_reg_3(regs);
	} else if (nr == SYS_sendfile) {
		in = arg_reg_2(regs);
		out = arg_reg_1(regs);
	} else if (nr == SYS_ioctl && arg_reg_2(regs) == FICLONE) {
		in = arg_reg_3(regs);
		out = arg_reg_1(regs);
	} else {
		return;
	}
	record_fd_rw(pi, in, false);
	record_fd_rw(pi, out, true);
}

static void handle_link_exit(ProcessInfo &pi, long nr, const user_regs_struct &regs) {
	if (regs.rax != 0) return;
	std::string src, dst;
	if (nr == SYS_symlink || nr == SYS_symlinkat) {
		dst = nr == SYS_symlink ? path_at(pi.pid, AT_FDCWD, arg_reg_2(regs))
		                        : path_at(pi.pid, arg_reg_2(regs), arg_reg_3(regs));
		src = read_string_from_tracee(pi.pid, arg_reg_1(regs));
		// Relative symlink contents are interpreted from the link's directory.
		if (!src.empty() && src[0] != '/') src = dst.substr(0, dst.rfind('/') + 1) + src;
	} else if (nr == SYS_linkat) {
		src = path_at(pi.pid, arg_reg_1(regs), arg_reg_2(regs));
		dst = path_at(pi.pid, arg_reg_3(regs), arg_reg_4(regs));
	} else {
		src = path_at(pi.pid, AT_FDCWD, arg_reg_1(regs));
		dst = path_at(pi.pid, AT_FDCWD, arg_reg_2(regs));
	}
	if (!src.empty() && !should_ignore_path(src)) pi.read_files.insert(src);
	if (!dst.empty() && !should_ignore_path(dst)) pi.write_files.insert(dst);
}

static void handle_rename_entry(ProcessInfo &pi, long nr, const user_regs_struct &regs) {
	const bool at = nr != SYS_rename && nr != SYS_unlink;
	pi.pending_rename_src = at ? path_at(pi.pid, arg_reg_1(regs), arg_reg_2(regs))
	                           : path_at(pi.pid, AT_FDCWD, arg_reg_1(regs));
	pi.pending_rename_dst.clear();
	if (nr == SYS_unlink || nr == SYS_unlinkat) return;
	pi.pending_rename_dst = at ? path_at(pi.pid, arg_reg_3(regs), arg_reg_4(regs))
	                           : path_at(pi.pid, AT_FDCWD, arg_reg_2(regs));
}

static void handle_rename_exit(ProcessInfo &pi, const user_regs_struct &regs) {
	if (regs.rax != 0) return;
	// A removed staging file cannot be a grouped Make target. Keep both
	// names if the operation exchanged files or left a hard link in place.
	struct stat st{};
	const auto &src = pi.pending_rename_src;
	if (!pi.pending_rename_dst.empty() && !pi.write_files.count(src) &&
	    !src.empty() && basename_of(pi.exe) == "mv") pi.read_files.insert(src);
	if (pi.write_files.count(src) && lstat(src.c_str(), &st) < 0 && errno == ENOENT) {
		pi.write_files.erase(src);
		pi.read_files.erase(src);
	}
	const auto &dst = pi.pending_rename_dst;
	if (!dst.empty() && !should_ignore_path(dst) && path_looks_file(dst))
		pi.write_files.insert(dst);
}

static void handle_dup_exit(ProcessInfo &pi, long sys_nr, const user_regs_struct &regs) {
	long ret = static_cast<long>(regs.rax);
	if (ret < 0) return;
	int newfd = static_cast<int>(ret);
	int oldfd = -1;
	if (sys_nr == SYS_dup) {
		oldfd = -2; // unknown from exit only; need entry to know arg
		(void)oldfd;
	} else if (sys_nr == SYS_dup2 || sys_nr == SYS_dup3) {
		// On dup2/dup3, return newfd equals arg2, but we also need arg1
		// Best effort: overwrite mapping if exists
	}
	// Try to resolve via /proc
	std::string path = resolve_fd_path(pi.pid, newfd);
	if (!path.empty()) {
		pi.fd_to_path[newfd] = path;
	}
}

static void handle_close_entry(ProcessInfo &pi, const user_regs_struct &regs) {
	int fd = static_cast<int>(arg_reg_1(regs));
	pi.fd_to_path.erase(fd);
}

static void capture_exec_info_on_entry(ProcessInfo &pi, const user_regs_struct &regs) {
	unsigned long filename = arg_reg_1(regs);
	unsigned long argv = arg_reg_2(regs);
	unsigned long envp = arg_reg_3(regs);
	pi.command = read_string_array_from_tracee(pi.pid, argv);
	pi.env.clear();
	pi.env_added.clear();
	pi.env_removed.clear();
	pi.env_changed.clear();
	if (g_include_environ) {
		std::vector<std::string> cur_env_vec = read_string_array_from_tracee(pi.pid, envp);
		// store nothing into pi.env to keep minimal; compute delta instead
		auto cur_map = vector_env_to_map(cur_env_vec);
		compute_env_delta(cur_map, g_env_baseline, pi.env_added, pi.env_removed, pi.env_changed);
	}
	// initial EXE from syscall path; will refine on EXEC event
	pi.exe = read_string_from_tracee(pi.pid, filename);
	if (pi.cwd.empty()) {
		pi.cwd = get_cwd_of(pi.pid);
	}
}

static void update_exe_on_exec_event(ProcessInfo &pi) {
	std::string ex = get_exe_of(pi.pid);
	if (!ex.empty()) pi.exe = ex;
	if (pi.cwd.empty()) pi.cwd = get_cwd_of(pi.pid);
	const std::string command0 = pi.command.empty() ? std::string() : pi.command[0];
	if (pi.group_pid != -1 && pi.group_pid != pi.pid) {
		pi.command_kind = pi.generator ? "generator-internal" : "compile-internal";
		return;
	}
	const auto launcher = tool_basename(command0);
	pi.compiler_launcher = (launcher == "ccache" || launcher == "sccache" ||
	                        launcher == "distcc" || launcher == "icecc") &&
	                       pi.command.size() > 1 && is_compiler_driver_name(pi.command[1]);
	auto generator = generator_kind(command0);
	if (generator.empty()) generator = generator_kind(pi.exe);
	if (!generator.empty()) {
		pi.command_kind = generator;
		pi.group_pid = pi.pid;
		pi.generator = true;
		pi.stdin_path = resolve_fd_path(pi.pid, STDIN_FILENO);
		pi.stdout_path = resolve_fd_path(pi.pid, STDOUT_FILENO);
	} else if (pi.compiler_launcher || is_compiler_driver_name(pi.exe) || is_compiler_driver_name(command0)) {
		pi.command_kind = "compile";
	} else if (is_ranlib_executable_name(command0) || is_ranlib_executable_name(pi.exe)) {
		pi.command_kind = "ranlib";
	} else if (is_ar_executable_name(pi.exe) || is_ar_executable_name(command0)) {
		pi.command_kind = "archive";
	} else if (is_strip_executable_name(command0) || is_strip_executable_name(pi.exe)) {
		pi.command_kind = "strip";
	} else if (is_objcopy_executable_name(pi.exe) || is_objcopy_executable_name(command0)) {
		pi.command_kind = "objcopy";
	} else if (is_as_executable_name(pi.exe) || is_as_executable_name(command0)) {
		pi.command_kind = "assemble";
	} else if (is_ld_executable_name(pi.exe) || is_ld_executable_name(command0)) {
		pi.command_kind = "link";
	} else if (is_elfedit_executable_name(pi.exe) || is_elfedit_executable_name(command0)) {
		pi.command_kind = "elfedit";
	} else {
		pi.command_kind = "process";
	}
	// A toolchain launcher may fork the real binary under the same name.
	// Only the outer invocation belongs in the replay recipe.
	if (is_semantic_command_kind(pi.command_kind)) pi.group_pid = pi.pid;
}

static void ensure_cwd(ProcessInfo &pi) {
	if (pi.cwd.empty()) pi.cwd = get_cwd_of(pi.pid);
}

static unsigned long long now_ms() {
	using namespace std::chrono;
	return (unsigned long long)duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

static bool write_all(int fd, const char *data, size_t size) {
	size_t off = 0;
	while (off < size) {
		ssize_t n = ::write(fd, data + off, size - off);
		if (n < 0) {
			if (errno == EINTR) continue;
			return false;
		}
		if (n == 0) return false;
		off += static_cast<size_t>(n);
	}
	return true;
}

static bool write_all(int fd, const std::string &s) {
	return write_all(fd, s.data(), s.size());
}

static bool is_absolute_path(const std::string &p) {
	return !p.empty() && p[0] == '/';
}

static std::string dirname_of(const std::string &p) {
	auto pos = p.find_last_of('/');
	if (pos == std::string::npos) return std::string();
	if (pos == 0) return std::string("/");
	return p.substr(0, pos);
}

static std::string join_path(const std::string &base, const std::string &path) {
	if (path.empty() || is_absolute_path(path)) return path;
	if (base.empty() || base == "/") return "/" + path;
	return base + "/" + path;
}

static std::string absolute_arg_path(const std::string &cwd, const std::string &arg) {
	if (arg.empty()) return {};
	return strip_deleted_suffix(join_path(cwd, arg));
}

static bool is_link_input_arg(const std::string &arg) {
	static const std::vector<std::string> suffixes = {
		".o", ".lo", ".a", ".so", ".dylib"
	};
	return has_any_suffix(arg, suffixes) || arg.find(".so.") != std::string::npos;
}

static bool path_exists_file(const std::string &path) {
	struct stat st{};
	return ::stat(path.c_str(), &st) == 0 && !S_ISDIR(st.st_mode);
}

static std::string replace_suffix(const std::string &path, const std::string &suffix) {
	const std::string dir = dirname_of(path);
	std::string base = basename_of(path);
	auto dot = base.find_last_of('.');
	if (dot != std::string::npos) base.resize(dot);
	const std::string out = base + suffix;
	return dir.empty() ? out : dir + "/" + out;
}

static bool extract_quoted_include(const std::string &line, std::string &included) {
	size_t i = 0;
	while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
	if (i >= line.size() || line[i] != '#') return false;
	++i;
	while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
	const std::string word = "include";
	if (line.compare(i, word.size(), word) != 0) return false;
	i += word.size();
	while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
	if (i >= line.size() || line[i] != '"') return false;
	++i;
	size_t end = line.find('"', i);
	if (end == std::string::npos) return false;
	included = line.substr(i, end - i);
	return !included.empty();
}

static void collect_local_includes(const std::string &path,
                                   const std::vector<std::string> &include_dirs,
                                   std::set<std::string> &read_files,
                                   std::set<std::string> &visited) {
	const std::string abs = strip_deleted_suffix(path);
	if (visited.find(abs) != visited.end()) return;
	visited.insert(abs);

	std::ifstream ifs(abs);
	if (!ifs.good()) return;

	std::string line;
	while (std::getline(ifs, line)) {
		std::string included;
		if (!extract_quoted_include(line, included)) continue;

		std::vector<std::string> search_dirs;
		const std::string source_dir = dirname_of(abs);
		if (!source_dir.empty()) search_dirs.push_back(source_dir);
		search_dirs.insert(search_dirs.end(), include_dirs.begin(), include_dirs.end());

		for (const std::string &dir : search_dirs) {
			const std::string candidate = join_path(dir, included);
			if (!path_exists_file(candidate)) continue;
			read_files.insert(candidate);
			collect_local_includes(candidate, include_dirs, read_files, visited);
			break;
		}
	}
}

// The compiler decides which conditional, forced and macro-generated
// includes are active. Clang can mmap them without issuing a read syscall.
static void record_compiler_input(ProcessInfo &pi, long nr, const user_regs_struct &regs) {
	const long fd = static_cast<long>(regs.rax);
	const auto flags = nr == SYS_open ? arg_reg_2(regs) : arg_reg_3(regs);
	if (fd < 0 || (flags & O_ACCMODE) != O_RDONLY || (flags & O_DIRECTORY)) return;
	const std::string path = resolve_fd_path(pi.pid, static_cast<int>(fd));
	if (path.empty() || path[0] != '/' || path.rfind("/usr/", 0) == 0 ||
	    path.rfind("/lib/", 0) == 0 || path.rfind("/lib64/", 0) == 0) return;
	static const std::vector<std::string> headers = {
		".h", ".hh", ".hpp", ".hxx", ".H", ".inc", ".inl", ".ipp", ".tcc", ".def"
	};
	if ((is_source_arg(path) || has_any_suffix(path, headers) ||
	     basename_of(path).find('.') == std::string::npos) && !should_ignore_path(path))
		pi.read_files.insert(path);
}

static void normalize_compile_entry(ProcessInfo &pi) {
	if (pi.command_kind != "compile" || pi.command.empty()) return;

	std::set<std::string> read_files;
	std::set<std::string> write_files;
	std::vector<std::string> source_files;
	std::vector<std::string> include_dirs;
	std::vector<std::string> library_dirs;

	bool forced = false;
	bool compile_only = false;
	bool preprocess_only = false;
	bool assemble_only = false;
	std::string explicit_output;

	for (size_t i = 1; i < pi.command.size(); ++i) {
		const std::string &arg = pi.command[i];
		if (arg.empty()) continue;

		if (arg == "-c") { compile_only = true; continue; }
		if (arg == "-E") { preprocess_only = true; continue; }
		if (arg == "-S") { assemble_only = true; continue; }

		if (arg == "-o" && i + 1 < pi.command.size()) {
			explicit_output = absolute_arg_path(pi.cwd, pi.command[++i]);
			continue;
		}
		if (arg.rfind("-o", 0) == 0 && arg.size() > 2) {
			explicit_output = absolute_arg_path(pi.cwd, arg.substr(2));
			continue;
		}

		if (arg == "-I" && i + 1 < pi.command.size()) {
			include_dirs.push_back(absolute_arg_path(pi.cwd, pi.command[++i]));
			continue;
		}
		if (arg.rfind("-I", 0) == 0 && arg.size() > 2) {
			include_dirs.push_back(absolute_arg_path(pi.cwd, arg.substr(2)));
			continue;
		}
		if (arg == "-L" && i + 1 < pi.command.size()) {
			library_dirs.push_back(absolute_arg_path(pi.cwd, pi.command[++i]));
			continue;
		}
		if (arg.rfind("-L", 0) == 0 && arg.size() > 2) {
			library_dirs.push_back(absolute_arg_path(pi.cwd, arg.substr(2)));
			continue;
		}
		if (arg == "-l" && i + 1 < pi.command.size()) {
			const std::string lib = pi.command[++i];
			for (const std::string &dir : library_dirs) {
				const std::string so = join_path(dir, "lib" + lib + ".so");
				const std::string a = join_path(dir, "lib" + lib + ".a");
				if (path_exists_file(so)) { read_files.insert(so); break; }
				if (path_exists_file(a)) { read_files.insert(a); break; }
			}
			continue;
		}
		if (arg.rfind("-l", 0) == 0 && arg.size() > 2) {
			const std::string lib = arg.substr(2);
			for (const std::string &dir : library_dirs) {
				const std::string so = join_path(dir, "lib" + lib + ".so");
				const std::string a = join_path(dir, "lib" + lib + ".a");
				if (path_exists_file(so)) { read_files.insert(so); break; }
				if (path_exists_file(a)) { read_files.insert(a); break; }
			}
			continue;
		}
		if ((arg == "-iquote" || arg == "-isystem" || arg == "-idirafter") && i + 1 < pi.command.size()) {
			include_dirs.push_back(absolute_arg_path(pi.cwd, pi.command[++i]));
			continue;
		}
		if ((arg == "-include" || arg == "-imacros") && i + 1 < pi.command.size()) {
			const std::string include_file = absolute_arg_path(pi.cwd, pi.command[++i]);
			if (path_exists_file(include_file)) read_files.insert(include_file);
			continue;
		}

		if (arg.rfind("-Wl,--version-script,", 0) == 0 ||
		    arg.rfind("-Wl,--version-script=", 0) == 0) {
			const size_t start = sizeof("-Wl,--version-script,") - 1;
			read_files.insert(absolute_arg_path(pi.cwd, arg.substr(start, arg.find(',', start) - start)));
			continue;
		}
		if (consume_language(pi.command, i, forced)) continue;
		if (compiler_option_takes_value(arg)) {
			if (i + 1 < pi.command.size()) ++i;
			continue;
		}
		if (arg[0] == '-') {
			continue;
		}

		const std::string abs = absolute_arg_path(pi.cwd, arg);
		if (forced || is_source_arg(arg)) {
			source_files.push_back(abs);
			read_files.insert(abs);
		} else if (is_link_input_arg(arg)) {
			read_files.insert(abs);
		}
	}

	if (!source_files.empty()) {
		std::set<std::string> visited;
		for (const auto &src : source_files) {
			if (!pi.read_files.count(src))
				collect_local_includes(src, include_dirs, read_files, visited);
		}
		for (const auto &path : pi.read_files) {
			// GCC's temporary assembler input is not a project dependency.
			if (ends_with(path, ".s") || ends_with(path, ".S")) continue;
			read_files.insert(path);
		}
	}

	if (!explicit_output.empty()) {
		if (!preprocess_only || explicit_output != "-") {
			write_files.insert(explicit_output);
		}
	} else if (!source_files.empty()) {
		if (compile_only) {
			write_files.insert(absolute_arg_path(pi.cwd, replace_suffix(basename_of(source_files.front()), ".o")));
		} else if (assemble_only) {
			write_files.insert(absolute_arg_path(pi.cwd, replace_suffix(basename_of(source_files.front()), ".s")));
		} else if (!preprocess_only) {
			write_files.insert(absolute_arg_path(pi.cwd, "a.out"));
		}
	}

	pi.read_files = read_files;
	pi.write_files = write_files;
}

static void normalize_ar_entry(ProcessInfo &pi) {
	if (pi.command_kind != "archive" || pi.command.size() < 3) return;

	std::set<std::string> read_files;
	std::set<std::string> write_files;

	size_t archive_idx = 0;
	for (size_t i = 1; i < pi.command.size(); ++i) {
		const std::string &arg = pi.command[i];
		if (arg.empty()) continue;
		if (i == 1 && arg.find('/') == std::string::npos && arg.find('.') == std::string::npos) continue;
		if (arg[0] == '-' && arg.find(".a") == std::string::npos) continue;
		if (archive_idx == 0) {
			archive_idx = i;
			break;
		}
	}
	if (archive_idx == 0 || archive_idx >= pi.command.size()) return;

	write_files.insert(absolute_arg_path(pi.cwd, pi.command[archive_idx]));
	for (size_t i = archive_idx + 1; i < pi.command.size(); ++i) {
		const std::string &arg = pi.command[i];
		if (is_link_input_arg(arg)) {
			read_files.insert(absolute_arg_path(pi.cwd, arg));
		}
	}

	pi.read_files = read_files;
	pi.write_files = write_files;
}

static void normalize_ranlib_entry(ProcessInfo &pi) {
	if (pi.command_kind != "ranlib" || pi.command.size() < 2) return;

	for (size_t i = 1; i < pi.command.size(); ++i) {
		const std::string &arg = pi.command[i];
		if (arg.empty() || arg[0] == '-') continue;
		if (!ends_with(arg, ".a")) continue;
		const std::string archive = absolute_arg_path(pi.cwd, arg);
		pi.read_files.clear();
		pi.write_files.clear();
		pi.read_files.insert(archive);
		pi.write_files.insert(archive);
		return;
	}
}

static bool objcopy_option_takes_value(const std::string &arg) {
	static const std::unordered_set<std::string> opts = {
		"-I", "-O", "-B", "-R", "-j", "-N", "-K", "-L", "-G", "-W",
		"--input-target", "--output-target", "--binary-architecture",
		"--remove-section", "--only-section", "--strip-symbol",
		"--keep-symbol", "--localize-symbol", "--globalize-symbol",
		"--weaken-symbol", "--redefine-sym", "--rename-section",
		"--set-section-flags", "--change-section-address",
		"--change-section-lma", "--change-section-vma",
		"--change-start", "--adjust-start", "--set-start"
	};
	return opts.find(arg) != opts.end();
}

static bool strip_option_takes_value(const std::string &arg) {
	static const std::unordered_set<std::string> opts = {
		"-o", "-I", "-O", "-F", "-R", "-K", "-N",
		"--output-file", "--input-target", "--output-target", "--target",
		"--remove-section", "--keep-section", "--strip-symbol",
		"--keep-symbol"
	};
	return opts.find(arg) != opts.end();
}

static bool parse_key_file_option(const std::string &arg, const std::string &prefix, std::string &file) {
	if (arg.rfind(prefix, 0) != 0) return false;
	const size_t eq = arg.find('=');
	if (eq == std::string::npos || eq + 1 >= arg.size()) return false;
	file = arg.substr(eq + 1);
	return true;
}

static void normalize_objcopy_entry(ProcessInfo &pi) {
	if (pi.command_kind != "objcopy" || pi.command.size() < 2) return;

	std::set<std::string> read_files;
	std::set<std::string> write_files;
	std::vector<std::string> positional;

	for (size_t i = 1; i < pi.command.size(); ++i) {
		const std::string &arg = pi.command[i];
		if (arg.empty()) continue;

		std::string section_file;
		if (parse_key_file_option(arg, "--add-section", section_file) ||
		    parse_key_file_option(arg, "--update-section", section_file) ||
		    parse_key_file_option(arg, "--add-symbol", section_file)) {
			const size_t colon = section_file.find(':');
			if (colon != std::string::npos) section_file.resize(colon);
			if (!section_file.empty()) read_files.insert(absolute_arg_path(pi.cwd, section_file));
			continue;
		}
		if (parse_key_file_option(arg, "--dump-section", section_file)) {
			if (!section_file.empty()) write_files.insert(absolute_arg_path(pi.cwd, section_file));
			continue;
		}
		if (arg.rfind("--add-gnu-debuglink=", 0) == 0) {
			read_files.insert(absolute_arg_path(pi.cwd, arg.substr(std::strlen("--add-gnu-debuglink="))));
			continue;
		}

		if (objcopy_option_takes_value(arg)) {
			if (i + 1 < pi.command.size()) ++i;
			continue;
		}
		if (arg[0] == '-') continue;
		positional.push_back(arg);
	}

	if (positional.size() >= 2) {
		read_files.insert(absolute_arg_path(pi.cwd, positional[positional.size() - 2]));
		write_files.insert(absolute_arg_path(pi.cwd, positional[positional.size() - 1]));
	} else if (positional.size() == 1) {
		const std::string file = absolute_arg_path(pi.cwd, positional[0]);
		read_files.insert(file);
		write_files.insert(file);
	}

	pi.read_files = read_files;
	pi.write_files = write_files;
}

static void normalize_strip_entry(ProcessInfo &pi) {
	if (pi.command_kind != "strip" || pi.command.size() < 2) return;

	std::set<std::string> read_files;
	std::set<std::string> write_files;
	std::vector<std::string> positional;
	std::string explicit_output;

	for (size_t i = 1; i < pi.command.size(); ++i) {
		const std::string &arg = pi.command[i];
		if (arg.empty()) continue;

		if ((arg == "-o" || arg == "--output-file") && i + 1 < pi.command.size()) {
			explicit_output = absolute_arg_path(pi.cwd, pi.command[++i]);
			continue;
		}
		if (arg.rfind("-o", 0) == 0 && arg.size() > 2) {
			explicit_output = absolute_arg_path(pi.cwd, arg.substr(2));
			continue;
		}
		if (arg.rfind("--output-file=", 0) == 0) {
			explicit_output = absolute_arg_path(pi.cwd, arg.substr(std::strlen("--output-file=")));
			continue;
		}

		if (strip_option_takes_value(arg)) {
			if (i + 1 < pi.command.size()) ++i;
			continue;
		}
		if (arg[0] == '-') continue;
		positional.push_back(arg);
	}

	if (!explicit_output.empty() && !positional.empty()) {
		read_files.insert(absolute_arg_path(pi.cwd, positional.front()));
		write_files.insert(explicit_output);
	} else {
		for (const std::string &arg : positional) {
			const std::string file = absolute_arg_path(pi.cwd, arg);
			read_files.insert(file);
			write_files.insert(file);
		}
	}

	pi.read_files = read_files;
	pi.write_files = write_files;
}

static bool assembler_option_takes_value(const std::string &arg) {
	static const std::unordered_set<std::string> opts = {
		"-o", "-I", "--defsym", "--gdwarf-sections", "--debug-prefix-map"
	};
	return opts.find(arg) != opts.end();
}

static void normalize_assemble_entry(ProcessInfo &pi) {
	if (pi.command_kind != "assemble" || pi.command.size() < 2) return;

	std::set<std::string> read_files;
	std::set<std::string> write_files;
	std::string explicit_output;

	for (size_t i = 1; i < pi.command.size(); ++i) {
		const std::string &arg = pi.command[i];
		if (arg.empty()) continue;
		if (arg == "-o" && i + 1 < pi.command.size()) {
			explicit_output = absolute_arg_path(pi.cwd, pi.command[++i]);
			continue;
		}
		if (arg.rfind("-o", 0) == 0 && arg.size() > 2) {
			explicit_output = absolute_arg_path(pi.cwd, arg.substr(2));
			continue;
		}
		if (assembler_option_takes_value(arg)) {
			if (i + 1 < pi.command.size()) ++i;
			continue;
		}
		if (arg[0] == '-') continue;
		read_files.insert(absolute_arg_path(pi.cwd, arg));
	}

	write_files.insert(explicit_output.empty() ? absolute_arg_path(pi.cwd, "a.out") : explicit_output);
	pi.read_files = read_files;
	pi.write_files = write_files;
}

static bool linker_option_takes_value(const std::string &arg) {
	static const std::unordered_set<std::string> opts = {
		"-o", "-L", "-l", "-T", "-u", "-e", "-m", "-b", "-A", "-F", "-f",
		"-soname", "--soname", "--entry", "--format", "--oformat",
		"--dynamic-linker", "--sysroot", "--build-id", "--hash-style",
		"--eh-frame-hdr", "--exclude-libs", "--version-script",
		"--undefined", "--defsym", "--wrap", "--Map", "-Map",
		"--dependency-file"
	};
	return opts.find(arg) != opts.end();
}

static bool linker_joined_option_with_value(const std::string &arg, const std::string &prefix, std::string &value) {
	if (arg.rfind(prefix, 0) != 0 || arg.size() <= prefix.size()) return false;
	value = arg.substr(prefix.size());
	return true;
}

static void add_local_library_input(const std::string &cwd,
                                    const std::vector<std::string> &library_dirs,
                                    const std::string &lib,
                                    std::set<std::string> &read_files) {
	for (const std::string &dir : library_dirs) {
		const std::string so = join_path(dir, "lib" + lib + ".so");
		const std::string a = join_path(dir, "lib" + lib + ".a");
		if (path_exists_file(so)) { read_files.insert(so); return; }
		if (path_exists_file(a)) { read_files.insert(a); return; }
	}
	(void)cwd;
}

static void normalize_link_entry(ProcessInfo &pi) {
	if (pi.command_kind != "link" || pi.command.size() < 2) return;

	std::set<std::string> read_files;
	std::set<std::string> write_files;
	std::vector<std::string> library_dirs;
	std::string explicit_output;

	for (size_t i = 1; i < pi.command.size(); ++i) {
		const std::string &arg = pi.command[i];
		if (arg.empty()) continue;

		std::string value;
		if (arg == "-o" && i + 1 < pi.command.size()) {
			explicit_output = absolute_arg_path(pi.cwd, pi.command[++i]);
			continue;
		}
		if (linker_joined_option_with_value(arg, "-o", value)) {
			explicit_output = absolute_arg_path(pi.cwd, value);
			continue;
		}
		if (arg == "-L" && i + 1 < pi.command.size()) {
			library_dirs.push_back(absolute_arg_path(pi.cwd, pi.command[++i]));
			continue;
		}
		if (linker_joined_option_with_value(arg, "-L", value)) {
			library_dirs.push_back(absolute_arg_path(pi.cwd, value));
			continue;
		}
		if (arg == "-l" && i + 1 < pi.command.size()) {
			add_local_library_input(pi.cwd, library_dirs, pi.command[++i], read_files);
			continue;
		}
		if (linker_joined_option_with_value(arg, "-l", value)) {
			add_local_library_input(pi.cwd, library_dirs, value, read_files);
			continue;
		}
		if ((arg == "-T" || arg == "--version-script") && i + 1 < pi.command.size()) {
			read_files.insert(absolute_arg_path(pi.cwd, pi.command[++i]));
			continue;
		}
		if (linker_joined_option_with_value(arg, "-T", value) ||
		    linker_joined_option_with_value(arg, "--version-script=", value)) {
			read_files.insert(absolute_arg_path(pi.cwd, value));
			continue;
		}
		if ((arg == "-Map" || arg == "--Map" || arg == "--dependency-file") && i + 1 < pi.command.size()) {
			write_files.insert(absolute_arg_path(pi.cwd, pi.command[++i]));
			continue;
		}
		if (linker_joined_option_with_value(arg, "-Map=", value) ||
		    linker_joined_option_with_value(arg, "--Map=", value) ||
		    linker_joined_option_with_value(arg, "--dependency-file=", value)) {
			write_files.insert(absolute_arg_path(pi.cwd, value));
			continue;
		}
		if (linker_option_takes_value(arg)) {
			if (i + 1 < pi.command.size()) ++i;
			continue;
		}
		if (arg[0] == '-') continue;
		if (is_link_input_arg(arg) || path_exists_file(absolute_arg_path(pi.cwd, arg))) {
			read_files.insert(absolute_arg_path(pi.cwd, arg));
		}
	}

	write_files.insert(explicit_output.empty() ? absolute_arg_path(pi.cwd, "a.out") : explicit_output);
	pi.read_files = read_files;
	pi.write_files = write_files;
}

static void normalize_elfedit_entry(ProcessInfo &pi) {
	if (pi.command_kind != "elfedit" || pi.command.size() < 2) return;

	std::set<std::string> read_files;
	std::set<std::string> write_files;
	for (size_t i = 1; i < pi.command.size(); ++i) {
		const std::string &arg = pi.command[i];
		if (arg.empty()) continue;
		if (arg[0] == '-') {
			if ((arg == "--input-mach" || arg == "--output-mach" ||
			     arg == "--input-type" || arg == "--output-type" ||
			     arg == "--input-osabi" || arg == "--output-osabi") &&
			    i + 1 < pi.command.size()) {
				++i;
			}
			continue;
		}
		const std::string file = absolute_arg_path(pi.cwd, arg);
		read_files.insert(file);
		write_files.insert(file);
	}
	pi.read_files = read_files;
	pi.write_files = write_files;
}

static void usage(const char *argv0) {
	std::cerr
		<< "Usage: " << argv0 << " trace [options] -- <command> [args...]\n"
		<< "       " << argv0 << " trace [options] <command> [args...]\n"
		<< "\nRun a command under ptrace and write a JSON build trace.\n"
		<< "\nOptions:\n"
		<< "  -o, --output <path>   Write JSON to file (default: compile.json).\n"
		<< "  -a, --append          Append entries to an existing JSON array file.\n"
		<< "      --no-environ      Do not capture environment deltas.\n"
		<< "  -h, --help            Show this help and exit.\n"
		<< "\nTrace format notes:\n"
		<< "  KIND=compile          gcc/g++/clang/clang++/cc/c++ driver command.\n"
		<< "  KIND=process          Normal process command.\n"
		<< "  Compiler internals such as cc1/as/ld children are folded into the driver\n"
		<< "  entry, so analyze does not split compiler commands further.\n";
}

static int run_trace(char **command, const std::string &out_path, bool append_mode,
                     bool direct_make);

int trace_make(char **argv, const std::string &output) {
	g_include_environ = false;
	return run_trace(argv, output, false, true);
}

int trace_main(int argc, char **argv) {
	if (argc < 2) {
		usage(argv[0]);
		return 1;
	}
	// Capture baseline environment before starting trace
	load_env_baseline();

	std::string out_path = "compile.json";
	bool append_mode = false;
	int idx = 1;
	for (; idx < argc; ++idx) {
		std::string a = argv[idx];
		if (a == "--") { ++idx; break; }
		if (a == "-h" || a == "--help") {
			usage(argv[0]);
			return 0;
		}
		if (a == "-o" || a == "--output") {
			if (idx + 1 >= argc) { usage(argv[0]); return 1; }
			out_path = argv[++idx];
			continue;
		}
		if (a == "-a" || a == "--append") {
			append_mode = true;
			continue;
		}
		if (a == "--no-environ") {
			g_include_environ = false;
			continue;
		}
		// If first non-option, treat as start of command (no explicit --)
		break;
	}
	if (idx >= argc) {
		usage(argv[0]);
		return 1;
	}

	std::vector<char*> cmd_argv;
	for (int i = idx; i < argc; ++i) cmd_argv.push_back(argv[i]);
	cmd_argv.push_back(nullptr);

	return run_trace(cmd_argv.data(), out_path, append_mode, false);
}

static int run_trace(char **command, const std::string &out_path, bool append_mode,
                     bool direct_make) {
	pid_t child = fork();
	if (child == -1) {
		perror("fork");
		return 1;
	}
	if (child == 0) {
		if (ptrace(PTRACE_TRACEME, 0, nullptr, nullptr) == -1) {
			perror("PTRACE_TRACEME");
			_exit(1);
		}
		kill(getpid(), SIGSTOP);
		if (direct_make && out_path == "-" && dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
			_exit(1);
		execvp(command[0], command);
		perror("execvp");
		_exit(1);
	}

	std::unordered_map<pid_t, ProcessInfo> processes;
	std::unordered_map<pid_t, SysState> states;

	int status = 0;
	if (waitpid(child, &status, 0) == -1) {
		perror("waitpid");
		return 1;
	}
	if (!(WIFSTOPPED(status) && WSTOPSIG(status) == SIGSTOP)) {
		std::cerr << "Unexpected initial stop\n";
	}

	long options = 0;
	options |= PTRACE_O_TRACESYSGOOD;
	options |= PTRACE_O_TRACEFORK;
	options |= PTRACE_O_TRACEVFORK;
	options |= PTRACE_O_TRACECLONE;
	options |= PTRACE_O_TRACEEXEC;
	options |= PTRACE_O_EXITKILL;
	if (ptrace(PTRACE_SETOPTIONS, child, nullptr, options) == -1) {
		perror("PTRACE_SETOPTIONS");
	}

	ProcessInfo &root = processes[child];
	root.pid = child;
	ensure_cwd(root);

	if (ptrace(PTRACE_SYSCALL, child, nullptr, nullptr) == -1) {
		perror("PTRACE_SYSCALL");
		return 1;
	}

	// Descendants may exit after the command whose status the caller needs.
	size_t exec_count = 0;
	int command_status = 1;
	std::set<pid_t> live;
	live.insert(child);
	std::set<pid_t> early_stops, newborn;

	while (!live.empty()) {
		pid_t pid = waitpid(-1, &status, __WALL);
		if (pid == -1) {
			if (errno == EINTR) continue;
			perror("waitpid(-1)");
			break;
		}

		if (WIFEXITED(status) || WIFSIGNALED(status)) {
			if (pid == child)
				command_status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
			live.erase(pid);
			// C++14-compatible insertion/access
			processes[pid].pid = pid;
			continue;
		}

		if (WIFSTOPPED(status)) {
			int sig = WSTOPSIG(status);
			// A fork event and the child's initial stop can arrive in either order.
			// Resume only after group membership is known and both stops arrived.
			if (sig == SIGSTOP && !live.count(pid)) {
				early_stops.insert(pid);
				continue;
			}
			if (sig == SIGSTOP && newborn.erase(pid)) sig = 0;
			if (sig == (SIGTRAP | 0x80)) {
				// syscall-stop
				user_regs_struct regs;
				if (ptrace(PTRACE_GETREGS, pid, nullptr, &regs) == -1) {
					// Could be gone
				} else {
					SysState &st = states[pid];
					ProcessInfo &pi = processes[pid];
					pi.pid = pid;
					ensure_cwd(pi);
					long nr = regs.orig_rax;
						if (!st.in_syscall) {
							// entry
							st.in_syscall = true;
							st.syscall_nr = nr;
							if (nr == SYS_execve) {
								capture_exec_info_on_entry(pi, regs);
							} else if (is_semantic_command_kind(pi.command_kind)) {
								// Compiler inputs are recorded on successful open, outputs from argv.
							} else if (nr == SYS_open || nr == SYS_openat) {
								handle_open_entry(pi, nr, regs);
							} else if (is_rename_or_unlink(nr)) {
							handle_rename_entry(pi, nr, regs);
						} else if (nr == SYS_close) {
							handle_close_entry(pi, regs);
						} else if (is_read_sys(nr)) {
							int fd = static_cast<int>(arg_reg_1(regs));
							record_fd_rw(pi, fd, false);
						} else if (is_write_sys(nr)) {
							int fd = static_cast<int>(arg_reg_1(regs));
							record_fd_rw(pi, fd, true);
						}
					} else {
						// exit
						if (is_semantic_command_kind(pi.command_kind)) {
							if ((pi.command_kind == "compile" || pi.command_kind == "compile-internal") &&
							    (st.syscall_nr == SYS_open || st.syscall_nr == SYS_openat))
								record_compiler_input(pi, st.syscall_nr, regs);
						} else if (st.syscall_nr == SYS_open || st.syscall_nr == SYS_openat) {
							handle_open_exit(pi, regs);
						} else if (is_rename_or_unlink(st.syscall_nr)) {
							handle_rename_exit(pi, regs);
						} else if (st.syscall_nr == SYS_link || st.syscall_nr == SYS_linkat ||
						           st.syscall_nr == SYS_symlink || st.syscall_nr == SYS_symlinkat) {
							handle_link_exit(pi, st.syscall_nr, regs);
						} else if (st.syscall_nr == SYS_copy_file_range || st.syscall_nr == SYS_sendfile ||
						           st.syscall_nr == SYS_splice || st.syscall_nr == SYS_ioctl) {
							handle_copy_exit(pi, st.syscall_nr, regs);
						} else if (st.syscall_nr == SYS_dup || st.syscall_nr == SYS_dup2 || st.syscall_nr == SYS_dup3) {
							handle_dup_exit(pi, st.syscall_nr, regs);
						}
						st.in_syscall = false;
						st.syscall_nr = -1;
					}
				}
				if (ptrace(PTRACE_SYSCALL, pid, nullptr, nullptr) == -1) {
					perror("PTRACE_SYSCALL loop");
				}
				continue;
			}

			if (sig == SIGTRAP) {
				// ptrace event
				unsigned long event = (status >> 16) & 0xffff;
				if (event == PTRACE_EVENT_FORK || event == PTRACE_EVENT_VFORK || event == PTRACE_EVENT_CLONE) {
					unsigned long newpid = 0;
					if (ptrace(PTRACE_GETEVENTMSG, pid, nullptr, &newpid) == -1) {
						perror("PTRACE_GETEVENTMSG");
					} else {
						live.insert(static_cast<pid_t>(newpid));
						// Initialize info
						ProcessInfo &pinfo = processes[static_cast<pid_t>(newpid)];
						pinfo.pid = static_cast<pid_t>(newpid);
						pinfo.parent_pid = pid;
						auto parent_it = processes.find(pid);
						if (parent_it != processes.end()) {
							pinfo.group_pid = parent_it->second.group_pid;
							if (pinfo.group_pid != -1) {
								pinfo.generator = parent_it->second.generator;
								pinfo.command_kind = pinfo.generator ? "generator-internal" : "compile-internal";
							}
						}
						ensure_cwd(pinfo);
						if (early_stops.erase(pinfo.pid)) {
							if (ptrace(PTRACE_SYSCALL, pinfo.pid, nullptr, nullptr) == -1)
								perror("PTRACE_SYSCALL child");
						} else {
							newborn.insert(pinfo.pid);
						}
					}
				} else if (event == PTRACE_EVENT_EXEC) {
					ProcessInfo &pi = processes[pid];
					update_exe_on_exec_event(pi);
					pi.exec_ts_ms = now_ms();
					pi.exec_order = ++exec_count;
				}
				if (ptrace(PTRACE_SYSCALL, pid, nullptr, nullptr) == -1) {
					perror("PTRACE_SYSCALL event");
				}
				continue;
			}

			// Deliver other signals as is
			if (ptrace(PTRACE_SYSCALL, pid, nullptr, sig) == -1) {
				perror("PTRACE_SYSCALL signal");
			}
		}
	}

	// A fork without exec runs the parent's code. Attribute its I/O to
	// the command that can actually be replayed, including nested forks.
	for (auto &kv : processes) {
		ProcessInfo &pi = kv.second;
		if (!pi.command.empty() || pi.group_pid != -1) continue;
		auto parent = processes.find(pi.parent_pid);
		while (parent != processes.end() && parent->second.command.empty())
			parent = processes.find(parent->second.parent_pid);
		if (parent != processes.end()) pi.group_pid = parent->first;
	}

	// Collapse compiler and generator helpers into their driver.
	// entry. The JSON keeps the user-facing compile invocation and its full I/O.
	for (const auto &kv : processes) {
		const ProcessInfo &pi = kv.second;
		if (pi.group_pid == -1 || pi.group_pid == pi.pid) continue;
		auto root_it = processes.find(pi.group_pid);
		if (root_it == processes.end()) continue;
		ProcessInfo &root = root_it->second;
		root.read_files.insert(pi.read_files.begin(), pi.read_files.end());
		root.write_files.insert(pi.write_files.begin(), pi.write_files.end());
	}

	for (auto &kv : processes) {
		ProcessInfo &pi = kv.second;
		if (pi.group_pid != -1 && pi.group_pid != pi.pid) continue;
		normalize_compile_entry(pi);
		normalize_ar_entry(pi);
		normalize_ranlib_entry(pi);
		normalize_objcopy_entry(pi);
		normalize_strip_entry(pi);
		normalize_assemble_entry(pi);
		normalize_link_entry(pi);
		normalize_elfedit_entry(pi);
	}

	// Preserve execution order even for events sharing a millisecond.
	std::vector<const ProcessInfo *> ordered;
	for (const auto &kv : processes) {
		const ProcessInfo &pi = kv.second;
		if (pi.group_pid == -1 || pi.group_pid == pi.pid) ordered.push_back(&pi);
	}
	std::sort(ordered.begin(), ordered.end(), [](const ProcessInfo *a, const ProcessInfo *b) {
		return a->exec_order < b->exec_order;
	});
	if (direct_make) {
		if (command_status != 0) return command_status;
		std::vector<TraceElement> trace;
		trace.reserve(ordered.size());
		for (const auto *pi : ordered) {
			TraceElement e;
			e.executable = pi->exe;
			e.kind = pi->command_kind;
			e.command = pi->command;
			e.cwd = pi->cwd;
			e.compiler_launcher = pi->compiler_launcher;
			e.exec_ts_ms = pi->exec_ts_ms;
			e.readfiles.assign(pi->read_files.begin(), pi->read_files.end());
			e.writefiles.assign(pi->write_files.begin(), pi->write_files.end());
			if (pi->generator && pi->read_files.count(pi->stdin_path)) e.stdin_path = pi->stdin_path;
			if (pi->generator && pi->write_files.count(pi->stdout_path)) e.stdout_path = pi->stdout_path;
			trace.push_back(std::move(e));
		}
		return write_make(trace, out_path);
	}

	std::ostringstream os;
	os << "[\n";
	bool first = true;
	for (const auto *entry : ordered) {
		const ProcessInfo &pi = *entry;
		if (!first) os << ",\n";
		first = false;
		os << "  {";
		os << "\"EXE\":";
		json::write_string(os, pi.exe);
		os << ",\"KIND\":";
		json::write_string(os, pi.command_kind);
		os << ",\"COMMAND\":";
		json::write_array(os, pi.command);
		if (pi.compiler_launcher) os << ",\"COMPILER_LAUNCHER\":true";
		// Keep ENV field for compatibility but typically empty when diffs are used
		os << ",\"ENV\":";
		json::write_array(os, pi.env);
		if (g_include_environ) {
			os << ",\"ENV_ADDED\":";
			json::write_array(os, pi.env_added);
			os << ",\"ENV_REMOVED\":";
			json::write_array(os, pi.env_removed);
			os << ",\"ENV_CHANGED\":";
			json::write_array(os, pi.env_changed);
		}
		os << ",\"CWD\":";
		json::write_string(os, pi.cwd);
		if (pi.generator && pi.read_files.count(pi.stdin_path)) {
			os << ",\"STDIN_FILE\":";
			json::write_string(os, pi.stdin_path);
		}
		if (pi.generator && pi.write_files.count(pi.stdout_path)) {
			os << ",\"STDOUT_FILE\":";
			json::write_string(os, pi.stdout_path);
		}
		os << ",\"EXEC_TS\":";
		os << pi.exec_ts_ms;
		os << ",\"READ_FILES\":";
		json::write_array(os, pi.read_files);
		os << ",\"WRITE_FILES\":";
		json::write_array(os, pi.write_files);
		os << "}";
	}
	os << "\n]\n";

	if (out_path.empty()) {
		std::cout << os.str();
		return command_status;
	}

	// Write or append to file
	auto trim_ws = [](const std::string &s) -> std::string {
		size_t b = 0, e = s.size();
		while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
		while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
		return s.substr(b, e - b);
	};

	std::string array_str = os.str();
	if (!append_mode) {
		int fd = ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd == -1) {
			perror("open output");
			std::cout << array_str;
			return 1;
		}
		if (!write_all(fd, array_str)) {
			perror("write output");
		}
		::close(fd);
		return command_status;
	}

	// Append mode: splice new array elements into existing JSON array file
	int fd = ::open(out_path.c_str(), O_RDWR | O_CREAT, 0644);
	if (fd == -1) {
		perror("open output");
		std::cout << array_str;
		return 1;
	}
	// Read existing content
	struct stat st{};
	if (fstat(fd, &st) == -1) {
		perror("fstat");
		st.st_size = 0;
	}
	std::string existing;
	if (st.st_size > 0) {
		existing.resize(static_cast<size_t>(st.st_size));
		// In C++14, std::string::data() is const; use &existing[0] for mutable buffer
		ssize_t rd = ::pread(fd, &existing[0], existing.size(), 0);
		if (rd < 0) {
			perror("read existing");
			existing.clear();
		} else {
			existing.resize(static_cast<size_t>(rd));
		}
	}

	if (existing.empty() || trim_ws(existing).empty()) {
		// Just write the new array
		if (ftruncate(fd, 0) == -1) {
			perror("ftruncate");
		}
		if (lseek(fd, 0, SEEK_SET) == -1) {
			perror("lseek");
		}
		ssize_t w = ::write(fd, array_str.data(), array_str.size());
		(void)w;
		::close(fd);
		return command_status;
	}

	// Extract inner of new array
	auto lbr = array_str.find('[');
	auto rbr = array_str.rfind(']');
	std::string new_inner;
	if (lbr != std::string::npos && rbr != std::string::npos && rbr > lbr) {
		new_inner = array_str.substr(lbr + 1, rbr - lbr - 1);
	} else {
		new_inner = trim_ws(array_str);
	}
	new_inner = trim_ws(new_inner);

	// Splice into existing array: find first '[' and last ']'
	auto first_l = existing.find('[');
	auto last_r = existing.rfind(']');
	if (first_l == std::string::npos || last_r == std::string::npos || last_r <= first_l) {
		// Fallback: append as a separate array block
		if (lseek(fd, 0, SEEK_END) == -1) {
			perror("lseek end");
		}
		const char *sep = "\n";
		if (!write_all(fd, sep, std::strlen(sep))) {
			perror("write output separator");
		}
		if (!write_all(fd, array_str)) {
			perror("write output append");
		}
		::close(fd);
		return command_status;
	}

	std::string head = existing.substr(0, last_r);
	std::string tail = existing.substr(last_r); // includes the closing ']...' possibly newline

	// Determine if existing array already has elements
	std::string existing_inner = existing.substr(first_l + 1, last_r - first_l - 1);
	bool existing_has_elems = !trim_ws(existing_inner).empty();

	std::ostringstream merged;
	merged << head;
	if (existing_has_elems && !new_inner.empty()) {
		merged << ",\n";
	} else if (!existing_has_elems && !new_inner.empty()) {
		merged << "\n";
	}
	if (!new_inner.empty()) {
		merged << new_inner;
	}
	merged << "]\n";

	std::string merged_str = merged.str();
	if (ftruncate(fd, 0) == -1) {
		perror("ftruncate write");
	}
	if (lseek(fd, 0, SEEK_SET) == -1) {
		perror("lseek write");
	}
	if (!write_all(fd, merged_str)) {
		perror("write output merge");
	}
	::close(fd);
	return command_status;
}
