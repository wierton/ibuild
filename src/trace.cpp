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

#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <set>
#include <iostream>
#include <sstream>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <chrono>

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
	std::string exe; // resolved post-exec via /proc/pid/exe
	std::vector<std::string> command; // argv at execve
	std::vector<std::string> env; // envp at execve (kept for compatibility; typically empty when diffs enabled)
	// Environment deltas vs baseline
	std::vector<std::string> env_added;   // "K=V"
	std::vector<std::string> env_removed; // "K"
	std::vector<std::string> env_changed; // "K=V" (new)
	std::string cwd; // captured early
	unsigned long long exec_ts_ms = 0; // epoch ms when exec completed

	std::unordered_map<int, std::string> fd_to_path;
	std::set<std::string> read_files;
	std::set<std::string> write_files;

	// Temporary storage for open/openat pending path
	std::string pending_open_path;
	// Temporary storage for rename destination
	std::string pending_rename_dst;
};

struct SysState {
	bool in_syscall = false;
	long syscall_nr = -1;
};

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
	SYS_pread64 = 17,
	SYS_pwrite64 = 18,
	SYS_readv = 19,
	SYS_writev = 20,
	SYS_dup = 32,
	SYS_dup2 = 33,
	SYS_execve = 59,
	SYS_rename = 82,
	SYS_openat = 257,
	SYS_renameat = 264,
	SYS_preadv = 295,
	SYS_pwritev = 296,
	SYS_dup3 = 292,
	SYS_renameat2 = 316,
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

static void handle_rename_entry(ProcessInfo &pi, long sys_nr, const user_regs_struct &regs) {
	pi.pending_rename_dst.clear();
	if (sys_nr == SYS_rename) {
		unsigned long newname = arg_reg_2(regs);
		pi.pending_rename_dst = read_string_from_tracee(pi.pid, newname);
	} else if (sys_nr == SYS_renameat) {
		unsigned long newname = arg_reg_4(regs);
		pi.pending_rename_dst = read_string_from_tracee(pi.pid, newname);
	} else if (sys_nr == SYS_renameat2) {
		unsigned long newname = arg_reg_4(regs);
		pi.pending_rename_dst = read_string_from_tracee(pi.pid, newname);
	}
}

static void handle_rename_exit(ProcessInfo &pi, const user_regs_struct &regs) {
	if (pi.pending_rename_dst.empty()) return;
	long ret = static_cast<long>(regs.rax);
	if (ret == 0) {
		// Success: consider destination as a write
		if (!should_ignore_path(pi.pending_rename_dst) && path_looks_file(pi.pending_rename_dst)) {
			pi.write_files.insert(pi.pending_rename_dst);
		}
	}
	pi.pending_rename_dst.clear();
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
}

static void ensure_cwd(ProcessInfo &pi) {
	if (pi.cwd.empty()) pi.cwd = get_cwd_of(pi.pid);
}

static unsigned long long now_ms() {
	using namespace std::chrono;
	return (unsigned long long)duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

static void usage(const char *argv0) {
	std::cerr
		<< "Usage: " << argv0 << " [options] -- <command> [args...]\n"
		<< "\nOptions:\n"
		<< "  -o, --output <path>   Write JSON to file instead of stdout\n"
		<< "  -a, --append          Append JSON entries to existing array file\n"
		<< "      --no-environ      Do not capture or output process environment\n"
		<< "  -h, --help            Show this help and exit\n";
}

int main(int argc, char **argv) {
	if (argc < 2) {
		usage(argv[0]);
		return 1;
	}
	// Capture baseline environment before starting trace
	load_env_baseline();

	std::string out_path;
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
		execvp(cmd_argv[0], cmd_argv.data());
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

	std::set<pid_t> live;
	live.insert(child);

	while (!live.empty()) {
		pid_t pid = waitpid(-1, &status, __WALL);
		if (pid == -1) {
			if (errno == EINTR) continue;
			perror("waitpid(-1)");
			break;
		}

		if (WIFEXITED(status) || WIFSIGNALED(status)) {
			live.erase(pid);
			// C++14-compatible insertion/access
			processes[pid].pid = pid;
			continue;
		}

		if (WIFSTOPPED(status)) {
			int sig = WSTOPSIG(status);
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
						} else if (nr == SYS_open || nr == SYS_openat) {
							handle_open_entry(pi, nr, regs);
						} else if (nr == SYS_rename || nr == SYS_renameat || nr == SYS_renameat2) {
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
						if (st.syscall_nr == SYS_open || st.syscall_nr == SYS_openat) {
							handle_open_exit(pi, regs);
						} else if (st.syscall_nr == SYS_rename || st.syscall_nr == SYS_renameat || st.syscall_nr == SYS_renameat2) {
							handle_rename_exit(pi, regs);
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
						// Ensure options are applied to the new tracee as well
						// if (ptrace(PTRACE_SETOPTIONS, static_cast<pid_t>(newpid), nullptr, options) == -1) {
						// 	perror("PTRACE_SETOPTIONS(child)");
						// }
						if (ptrace(PTRACE_SYSCALL, static_cast<pid_t>(newpid), nullptr, nullptr) == -1) {
							// child might not be in a ptrace-stop yet; ignore
						}
						// Initialize info
						ProcessInfo &pinfo = processes[static_cast<pid_t>(newpid)];
						pinfo.pid = static_cast<pid_t>(newpid);
						ensure_cwd(pinfo);
					}
				} else if (event == PTRACE_EVENT_EXEC) {
					ProcessInfo &pi = processes[pid];
					update_exe_on_exec_event(pi);
					pi.exec_ts_ms = now_ms();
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

	// Output JSON
	std::ostringstream os;
	os << "[\n";
	bool first = true;
	for (auto &kv : processes) {
		const ProcessInfo &pi = kv.second;
		if (!first) os << ",\n";
		first = false;
		os << "  {";
		os << "\"EXE\":";
		json::write_string(os, pi.exe);
		os << ",\"COMMAND\":";
		json::write_array(os, pi.command);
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
		return 0;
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
			return 0;
		}
		ssize_t w = ::write(fd, array_str.data(), array_str.size());
		(void)w;
		::close(fd);
		return 0;
	}

	// Append mode: splice new array elements into existing JSON array file
	int fd = ::open(out_path.c_str(), O_RDWR | O_CREAT, 0644);
	if (fd == -1) {
		perror("open output");
		std::cout << array_str;
		return 0;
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
		return 0;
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
		(void)::write(fd, sep, std::strlen(sep));
		(void)::write(fd, array_str.data(), array_str.size());
		::close(fd);
		return 0;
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
	(void)::write(fd, merged_str.data(), merged_str.size());
	::close(fd);
	return 0;
}


