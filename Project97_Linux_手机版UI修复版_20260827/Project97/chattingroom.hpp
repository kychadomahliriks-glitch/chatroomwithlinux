#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <chrono>
#include <random>
#include <unordered_set>
#include <iomanip>
#include <ctime>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <WinSock2.h>
#include <WS2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "ai_service.hpp"
#ifdef _WIN32
#pragma comment(lib, "Ws2_32.lib")
#endif

namespace fs = std::filesystem;
namespace chitchat {

constexpr unsigned short PORT_BEGIN = 8080;
constexpr unsigned short PORT_END = 10000;
inline unsigned short activePort = PORT_BEGIN;
constexpr std::size_t MAX_UPLOAD = 100U * 1024U * 1024U;

inline std::mutex visitorMutex;
inline std::unordered_map<std::string, std::size_t> visitorNumbers;
inline std::size_t nextVisitorNumber = 1;
inline bool visitorsLoaded = false;

// replyTo 放在持久化记录的末尾。旧版本日志在消息正文后直接结束，
// 因而读取时可把缺失的 replyTo 当作 0，无需额外执行数据迁移。
struct Message { std::size_t id, room; std::string author, text, ip; long long time; bool global{}; std::size_t replyTo{}; };
struct Post { std::size_t id, parent; std::string title, author, body; long long time; };
struct Summary { std::size_t id, room, messageId; std::string content, provider, model; long long time; };
// roomId 用于关联公开帖子与独立存储的聊天话题；帖子和聊天消息仍是两套数据实体。
struct ForumPost { std::size_t id; std::string authorId, author, authorIp, title, body; long long created, updated; std::size_t roomId{}; };
struct ForumComment { std::size_t id, postId, parentId; std::string authorId, author, authorIp, body; long long time; };
inline std::mutex chatMutex;
inline std::mutex historyFileMutex;
inline std::mutex postFileMutex;
inline std::mutex summaryFileMutex;
inline std::mutex aiMutex;
inline std::unordered_map<std::size_t, long long> aiLastAttempt;
inline std::vector<Message> messages;
inline std::vector<Post> posts;
inline std::size_t nextMessageId = 1;
inline std::size_t nextPostId = 1;
inline std::vector<Summary> summaries;
inline std::size_t nextSummaryId = 1;
inline bool historyLoaded = false;
inline std::mutex adminMutex;
inline std::unordered_map<std::string, long long> adminSessions;
inline std::mutex muteMutex;
inline std::unordered_set<std::string> mutedIps;
inline bool mutedLoaded = false;
inline std::mutex forumMutex;
inline std::mutex forumFileMutex;
inline std::vector<ForumPost> forumPosts;
inline std::vector<ForumComment> forumComments;
inline std::unordered_set<std::string> forumLikes;
inline std::size_t nextForumPostId = 1;
inline std::size_t nextForumCommentId = 1;
inline bool forumLoaded = false;

// 平台套接字类型统一别名，避免业务层散落 Windows/Linux 条件判断。
#ifdef _WIN32
using SocketHandle = SOCKET;
using SocketLength = int;
constexpr SocketHandle INVALID_HANDLE = INVALID_SOCKET;
#else
using SocketHandle = int;
using SocketLength = socklen_t;
constexpr SocketHandle INVALID_HANDLE = -1;
#endif

// RAII 包装：Windows 负责初始化 Winsock，Linux 分支不需要全局初始化。
struct Winsock {
#ifdef _WIN32
	WSADATA data{};
	bool ok{WSAStartup(MAKEWORD(2, 2), &data) == 0};
	~Winsock() { if (ok) WSACleanup(); }
#else
	bool ok{true};
#endif
};

struct Socket {
	SocketHandle value{INVALID_HANDLE};
	explicit Socket(SocketHandle s) : value(s) {}
	~Socket() {
		if (value == INVALID_HANDLE) return;
#ifdef _WIN32
		closesocket(value);
#else
		close(value);
#endif
	}
	Socket(const Socket&) = delete;
	Socket& operator=(const Socket&) = delete;
};

// 工具函数
inline bool sendAll(SocketHandle s, const char* p, std::size_t n) {
	while (n) {
		const int amount = send(s, p, static_cast<int>(std::min<std::size_t>(n, 1U << 20)), 0);
		if (amount <= 0) return false;
		p += amount;
		n -= static_cast<std::size_t>(amount);
	}
	return true;
}

inline bool sendAll(SocketHandle s, std::string_view v) {
	return sendAll(s, v.data(), v.size());
}

inline std::string trim(std::string s) {
	const auto a = s.find_first_not_of(" \t\r\n");
	if (a == s.npos) return {};
	return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

inline std::string lower(std::string s) {
	for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

inline std::string decode(std::string_view in) {
	std::string out;
	out.reserve(in.size());
	for (std::size_t i = 0; i < in.size(); ++i) {
		if (in[i] == '%' && i + 2 < in.size()) {
			unsigned v{};
			std::istringstream h(std::string(in.substr(i + 1, 2)));
			if (h >> std::hex >> v) {
				out += static_cast<char>(v);
				i += 2;
				continue;
			}
		}
		out += in[i] == '+' ? ' ' : in[i];
	}
	return out;
}

inline std::string encodeUrl(std::string_view text) {
	static constexpr char hex[] = "0123456789ABCDEF";
	std::string out;
	for (unsigned char c : text) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
		else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
	}
	return out;
}

inline std::string safeName(std::string s) {
	// 此处不要直接用窄字符串构造 std::filesystem::path。Windows 会按当前 ANSI
	// 代码页转换，中文等 UTF-8 文件名可能触发异常，并导致处理请求的后台线程退出。
	if (const auto separator = s.find_last_of("/\\"); separator != s.npos)
		s.erase(0, separator + 1);
	s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char c) {
		return c < 32 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos;
	}), s.end());
	while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
	return s == "." || s == ".." ? std::string{} : s;
}

inline std::string jsonEscape(std::string_view s) {
	std::string o;
	static constexpr char hex[] = "0123456789ABCDEF";
	for (const unsigned char c : s) {
		if (c == '"') o += "\\\"";
		else if (c == '\\') o += "\\\\";
		else if (c == '\n') o += "\\n";
		else if (c == '\r') o += "\\r";
		else if (c == '\t') o += "\\t";
		else if (c < 32) { o += "\\u00"; o += hex[c >> 4]; o += hex[c & 15]; }
		else o += static_cast<char>(c);
	}
	return o;
}

inline std::string queryValue(std::string_view target, std::string_view key) {
	auto q = target.find('?');
	if (q == target.npos) return {};
	auto query = target.substr(q + 1);
	while (!query.empty()) {
		auto amp = query.find('&');
		auto part = query.substr(0, amp);
		auto eq = part.find('=');
		if (eq != part.npos && part.substr(0, eq) == key) return decode(part.substr(eq + 1));
		if (amp == query.npos) break;
		query.remove_prefix(amp + 1);
	}
	return {};
}

// 使用 TCP 对端地址识别访客。当前项目没有单独账号系统，因此同一 IP
// 会被映射到稳定的“访客N”身份，论坛和聊天共用这套身份。
inline std::string clientIp(SocketHandle s) {
	sockaddr_storage address{};
	SocketLength length = sizeof(address);
	if (getpeername(s, reinterpret_cast<sockaddr*>(&address), &length) != 0)
		return "unknown";
	std::array<char, INET6_ADDRSTRLEN> text{};
	const void* raw = nullptr;
	if (address.ss_family == AF_INET)
		raw = &reinterpret_cast<const sockaddr_in*>(&address)->sin_addr;
	else if (address.ss_family == AF_INET6)
		raw = &reinterpret_cast<const sockaddr_in6*>(&address)->sin6_addr;
	if (!raw || !inet_ntop(address.ss_family, raw, text.data(), static_cast<SocketLength>(text.size())))
		return "unknown";
	return text.data();
}

inline std::string visitorJson(SocketHandle s, const fs::path& root) {
	const std::string ip = clientIp(s);
	std::size_t number{};
	{
		std::lock_guard lock(visitorMutex);
		const fs::path record = root / "visitors.txt";
		if (!visitorsLoaded) {
			std::ifstream input(record);
			std::string savedIp;
			std::size_t savedNumber{};
			while (input >> savedIp >> savedNumber) {
				visitorNumbers[savedIp] = savedNumber;
				nextVisitorNumber = std::max(nextVisitorNumber, savedNumber + 1);
			}
			visitorsLoaded = true;
		}
		auto [it, inserted] = visitorNumbers.try_emplace(ip, nextVisitorNumber);
		if (inserted) {
			++nextVisitorNumber;
			std::ofstream output(record, std::ios::app);
			output << ip << '\t' << it->second << '\n';
		}
		number = it->second;
	}
	std::ostringstream json;
	json << R"({"name":"访客)" << number << R"(","number":)" << number
		 << R"(,"ip":")" << jsonEscape(ip) << R"("})";
	return json.str();
}

inline fs::path appDir() {
#ifdef _WIN32
	std::array<wchar_t, 32768> b{};
	DWORD n = GetModuleFileNameW(nullptr, b.data(), static_cast<DWORD>(b.size()));
	return fs::path(std::wstring_view(b.data(), n)).parent_path();
#else
	// Linux 通过 /proc/self/exe 获得程序真实位置，静态页面与数据均相对可执行文件存放。
	std::array<char, PATH_MAX> path{};
	const ssize_t length = readlink("/proc/self/exe", path.data(), path.size() - 1);
	if (length <= 0) return fs::current_path();
	return fs::path(std::string_view(path.data(), static_cast<std::size_t>(length))).parent_path();
#endif
}

// Windows 在文件系统边界把 UTF-8 转为宽字符；Linux 原生路径字节即使用 UTF-8。
inline fs::path utf8Path(std::string_view text) {
	if (text.empty()) return {};
#ifdef _WIN32
	const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
	if (n <= 0) return {};
	std::wstring wide(static_cast<std::size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide.data(), n);
	return fs::path(wide);
#else
	// std::filesystem::path 不保证所有标准库版本都直接接受 string_view，
	// 先复制为 string 可兼容 GCC 11 等服务器常用编译器。
	return fs::path(std::string(text));
#endif
}

inline std::string typeFor(const fs::path& p) {
	auto e = lower(p.extension().string());
	if (e == ".html") return "text/html; charset=utf-8";
	if (e == ".pdf") return "application/pdf";
	if (e == ".png") return "image/png";
	if (e == ".jpg" || e == ".jpeg") return "image/jpeg";
	if (e == ".gif") return "image/gif";
	if (e == ".webp") return "image/webp";
	if (e == ".txt" || e == ".md") return "text/plain; charset=utf-8";
	if (e == ".zip") return "application/zip";
	return "application/octet-stream";
}

inline std::string formValue(std::string_view body, std::string_view key) {
	std::string target{"?"};
	target.append(body);
	return queryValue(target, key);
}

inline bool isImageFile(const fs::path& path) {
	const auto extension = lower(path.extension().string());
	return extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".gif" || extension == ".webp";
}

// HTTP 响应
inline void response(SocketHandle s, int code, std::string_view reason, std::string_view type, std::string_view body) {
	std::ostringstream h;
	h << "HTTP/1.1 " << code << ' ' << reason << "\r\nContent-Type: " << type
	  << "\r\nContent-Length: " << body.size() << "\r\nConnection: close\r\n\r\n";
	sendAll(s, h.str());
	sendAll(s, body);
}

inline bool fileResponse(SocketHandle s, const fs::path& p, std::string_view download = {}) {
#ifdef _WIN32
	// Windows 分支继续使用标准文件流分块发送，保持现有 WinSock 行为。
	std::ifstream f(p, std::ios::binary);
	if (!f) return false;
	std::ostringstream h;
	h << "HTTP/1.1 200 OK\r\nContent-Type: " << typeFor(p) << "\r\nContent-Length: "
	  << fs::file_size(p) << "\r\nConnection: close\r\n";
	if (!download.empty()) h << "Content-Disposition: attachment; filename*=UTF-8''" << download << "\r\n";
	h << "\r\n";
	if (!sendAll(s, h.str())) return false;
	std::array<char, 65536> b{};
	while (f) {
		f.read(b.data(), b.size());
		if (f.gcount() > 0 && !sendAll(s, b.data(), static_cast<std::size_t>(f.gcount()))) return false;
	}
	return true;
#else
	// Linux 使用内核 sendfile 在文件描述符和 socket 之间直接搬运数据，
	// 避免“大文件 -> 用户态缓冲区 -> socket”的额外复制，同时仍复用现有 HTTP 路由、
	// 话题目录和文件名校验，不另开 6060 端口，也不会绕过文件访问规则。
	Socket file(open(p.c_str(), O_RDONLY | O_CLOEXEC));
	if (file.value == INVALID_HANDLE) return false;
	struct stat information{};
	if (fstat(file.value, &information) != 0 || !S_ISREG(information.st_mode) || information.st_size < 0) return false;

	std::ostringstream h;
	h << "HTTP/1.1 200 OK\r\nContent-Type: " << typeFor(p) << "\r\nContent-Length: "
	  << static_cast<unsigned long long>(information.st_size) << "\r\nConnection: close\r\n";
	if (!download.empty()) h << "Content-Disposition: attachment; filename*=UTF-8''" << download << "\r\n";
	h << "\r\n";
	if (!sendAll(s, h.str())) return false;

	off_t offset = 0;
	while (offset < information.st_size) {
		const auto remaining = static_cast<unsigned long long>(information.st_size - offset);
		const std::size_t amount = static_cast<std::size_t>(std::min<unsigned long long>(remaining, 1U << 20));
		const ssize_t sent = sendfile(s, file.value, &offset, amount);
		if (sent > 0) continue;
		if (sent < 0 && errno == EINTR) continue;
		// 返回 0 但文件尚未发完通常表示文件在传输期间被截断，按失败处理。
		return false;
	}
	return true;
#endif
}

// 请求结构
struct Request {
	std::string method, target, body;
	std::size_t length{};
	fs::path uploadTemp;
	~Request() {
		if (!uploadTemp.empty()) {
			std::error_code ignored;
			fs::remove(uploadTemp, ignored);
		}
	}
};

// 读取 HTTP 头和请求体。普通请求体保存在内存中；大文件上传会先写入
// upload_tmp 临时文件，避免上传 100 MB 文件时占用同等大小的连续内存。
inline bool readRequest(SocketHandle s, Request& r, const fs::path& root) {
	std::string data;
	std::array<char, 8192> b{};
	std::size_t end;
	while ((end = data.find("\r\n\r\n")) == data.npos) {
		int n = recv(s, b.data(), static_cast<int>(b.size()), 0);
		if (n <= 0 || data.size() + n > 65536) return false;
		data.append(b.data(), n);
	}
	std::istringstream hs(data.substr(0, end));
	std::string line, version;
	if (!std::getline(hs, line)) return false;
	std::istringstream first(trim(line));
	if (!(first >> r.method >> r.target >> version)) return false;
	while (std::getline(hs, line)) {
		auto c = line.find(':');
		if (c != line.npos && lower(trim(line.substr(0, c))) == "content-length") {
			try { r.length = std::stoull(trim(line.substr(c + 1))); }
			catch (...) { return false; }
		}
	}
	if (r.length > MAX_UPLOAD) return false;
	data.erase(0, end + 4);
	if (data.size() > r.length) data.resize(r.length);

	const bool fileUpload = r.method == "POST" &&
		(r.target.starts_with("/api/upload?name=") || r.target.starts_with("/api/post-upload?"));
	if (fileUpload) {
		std::error_code ec;
		const fs::path tempDir = root / "upload_tmp";
		fs::create_directories(tempDir, ec);
		if (ec) return false;
		static std::atomic<unsigned long long> sequence{};
		const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
		r.uploadTemp = tempDir / ("upload_" + std::to_string(stamp) + "_" +
			std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)) + ".tmp");
		std::ofstream output(r.uploadTemp, std::ios::binary | std::ios::trunc);
		if (!output) return false;
		if (!data.empty()) output.write(data.data(), static_cast<std::streamsize>(data.size()));
		std::size_t received = data.size();
		while (received < r.length) {
			const auto wanted = static_cast<int>(std::min<std::size_t>(b.size(), r.length - received));
			const int n = recv(s, b.data(), wanted, 0);
			if (n <= 0) return false;
			output.write(b.data(), n);
			if (!output) return false;
			received += static_cast<std::size_t>(n);
		}
		output.close();
		return output.good();
	}

	r.body = std::move(data);
	try { r.body.reserve(r.length); }
	catch (const std::bad_alloc&) { return false; }
	while (r.body.size() < r.length) {
		const auto wanted = static_cast<int>(std::min<std::size_t>(b.size(), r.length - r.body.size()));
		const int n = recv(s, b.data(), wanted, 0);
		if (n <= 0) return false;
		r.body.append(b.data(), static_cast<std::size_t>(n));
	}
	return true;
}

// 确保目标目录存在后再提交上传；大文件从临时路径移动，失败时不会留下半个目标文件。
inline bool commitUpload(Request& request, const fs::path& destination) {
	if (request.uploadTemp.empty()) return false;
	std::error_code ec;
	fs::create_directories(destination.parent_path(), ec);
	if (ec) return false;
	fs::copy_file(request.uploadTemp, destination, fs::copy_options::overwrite_existing, ec);
	if (ec) return false;
	fs::remove(request.uploadTemp, ec);
	if (ec) return false;
	request.uploadTemp.clear();
	return true;
}

inline std::string listJson(const fs::path& dir) {
	std::ostringstream j;
	j << '[';
	bool first = true;
	for (auto& e : fs::directory_iterator(dir)) {
		if (!e.is_regular_file()) continue;
		if (!first) j << ',';
		first = false;
		j << R"({"name":")" << jsonEscape(e.path().filename().string()) << R"(","size":)" << e.file_size() << '}';
	}
	j << ']';
	return j.str();
}

// 返回指定话题中 after 之后的增量消息，供前端轮询，避免每次重传全部历史。
inline std::string messagesJson(std::size_t room, std::size_t after) {
	std::lock_guard lock(chatMutex);
	std::ostringstream j;
	j << '[';
	bool first = true;
	for (const auto& m : messages) {
		// 每个话题的消息必须严格隔离。即使是系统/全局消息，也只能出现在消息记录的
		// room 对应话题中；room=0 专门表示公共讨论区。
		if (m.id <= after || m.room != room) continue;
		if (!first) j << ',';
		first = false;
		// 在服务端解析被回复消息的作者与正文，前端无需为了显示引用内容再请求旧分页。
		const auto reply = m.replyTo == 0 ? messages.end() : std::find_if(messages.begin(), messages.end(), [&m](const Message& item) {
			return item.id == m.replyTo && item.room == m.room;
		});
		j << R"({"id":)" << m.id << R"(,"author":")" << jsonEscape(m.author)
		  << R"(","text":")" << jsonEscape(m.text) << R"(","time":)" << m.time
		  << R"(,"global":)" << (m.global ? "true" : "false") << R"(,"replyTo":)" << m.replyTo;
		if (reply != messages.end()) j << R"(,"replyAuthor":")" << jsonEscape(reply->author)
			<< R"(","replyText":")" << jsonEscape(reply->text) << '"';
		j << '}';
	}
	j << ']';
	return j.str();
}

inline std::string postsJson() {
	std::lock_guard lock(chatMutex);
	auto sorted = posts;
	std::sort(sorted.begin(), sorted.end(), [](const Post& a, const Post& b) { return a.time > b.time || (a.time == b.time && a.id > b.id); });
	std::ostringstream j;
	j << '[';
	bool first = true;
	for (const auto& p : sorted) {
		if (!first) j << ',';
		first = false;
		j << R"({"id":)" << p.id << R"(,"parent":)" << p.parent << R"(,"title":")" << jsonEscape(p.title)
		  << R"(","author":")" << jsonEscape(p.author) << R"(","body":")"
		  << jsonEscape(p.body) << R"(","time":)" << p.time << '}';
	}
	j << ']';
	return j.str();
}

inline bool roomExists(std::size_t room) {
	if (room == 0) return true;
	std::lock_guard lock(chatMutex);
	return std::any_of(posts.begin(), posts.end(), [room](const Post& post) { return post.id == room; });
}

inline std::string summariesJson(std::size_t room) {
	std::lock_guard lock(chatMutex);
	std::ostringstream json;
	json << '[';
	bool first = true;
	for (auto iterator = summaries.rbegin(); iterator != summaries.rend(); ++iterator) {
		if (iterator->room != room) continue;
		if (!first) json << ',';
		first = false;
		json << R"({"id":)" << iterator->id << R"(,"room":)" << iterator->room
			 << R"(,"messageId":)" << iterator->messageId << R"(,"content":")" << jsonEscape(iterator->content)
			 << R"(","provider":")" << jsonEscape(iterator->provider) << R"(","model":")"
			 << jsonEscape(iterator->model) << R"(","time":)" << iterator->time << '}';
	}
	json << ']';
	return json.str();
}

inline std::string visitorName(SocketHandle s, const fs::path& root) {
	const std::string ip = clientIp(s);
	visitorJson(s, root);
	std::lock_guard lock(visitorMutex);
	return "访客" + std::to_string(visitorNumbers[ip]);
}

inline void loadMuted(const fs::path& root) {
	std::lock_guard lock(muteMutex);
	if (mutedLoaded) return;
	std::ifstream input(root / "muted.txt");
	std::string ip;
	while (input >> ip) mutedIps.insert(ip);
	mutedLoaded = true;
}

inline bool isMuted(const fs::path& root, const std::string& ip) {
	loadMuted(root);
	std::lock_guard lock(muteMutex);
	return mutedIps.contains(ip);
}

inline void saveMuted(const fs::path& root) {
	std::ofstream output(root / "muted.txt", std::ios::trunc);
	for (const auto& ip : mutedIps) output << ip << '\n';
}

inline bool adminPasswordValid(const fs::path& root, std::string_view user, std::string_view password) {
	if (user != "admin") return false;
	const fs::path config = root / "admin_password.txt";
	if (!fs::exists(config)) { std::ofstream create(config); create << "Project97@2026\n"; }
	std::ifstream input(config);
	std::string expected;
	std::getline(input, expected);
	return trim(expected) == password;
}

// 管理员令牌只保存在内存中并设置有效期，服务重启后自动失效。
inline std::string createAdminToken() {
	std::random_device random;
	std::ostringstream token;
	token << std::hex << random() << random() << random() << random();
	const auto expires = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() + 28800;
	std::lock_guard lock(adminMutex);
	adminSessions[token.str()] = expires;
	return token.str();
}

inline bool adminAuthorized(std::string_view target) {
	const auto token = queryValue(target, "token");
	const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	std::lock_guard lock(adminMutex);
	auto it = adminSessions.find(token);
	return it != adminSessions.end() && it->second >= now;
}

inline std::string adminMessagesJson(const fs::path& root) {
	loadMuted(root);
	std::unordered_set<std::string> muted;
	{ std::lock_guard lock(muteMutex); muted = mutedIps; }
	std::vector<Message> history;
	{
		std::ifstream input(root / "chat_history.log");
		Message m{}; int global{};
		while (input >> m.id >> m.room >> m.time >> global >> std::quoted(m.ip) >> std::quoted(m.author) >> std::quoted(m.text)) {
			// std::quoted 字段内部允许换行。先完整读取到正文的闭合引号，再读取该记录
			// 剩余部分，才能安全取得可选的回复消息编号。
			std::string tail; std::getline(input, tail); std::istringstream optional(tail);
			m.global = global != 0; m.replyTo = 0; optional >> m.replyTo;
			history.push_back(std::move(m));
		}
	}
	std::ostringstream j;
	j << '[';
	bool first = true;
	for (const auto& m : history) {
		if (!first) j << ',';
		first = false;
		j << R"({"id":)" << m.id << R"(,"room":)" << m.room << R"(,"author":")" << jsonEscape(m.author)
		  << R"(","ip":")" << jsonEscape(m.ip) << R"(","text":")" << jsonEscape(m.text)
		  << R"(","time":)" << m.time << R"(,"global":)" << (m.global ? "true" : "false")
		  << R"(,"replyTo":)" << m.replyTo << R"(,"muted":)" << (muted.contains(m.ip) ? "true" : "false") << '}';
	}
	j << ']';
	return j.str();
}

// 聊天、话题和总结日常采用追加写入以降低磁盘开销；删除操作才重写完整快照。
inline void appendHistory(const fs::path& root, const Message& m) {
	std::lock_guard lock(historyFileMutex);
	std::ofstream output(root / "chat_history.log", std::ios::app);
	output << m.id << ' ' << m.room << ' ' << m.time << ' ' << (m.global ? 1 : 0) << ' '
		   << std::quoted(m.ip) << ' ' << std::quoted(m.author) << ' ' << std::quoted(m.text) << ' ' << m.replyTo << '\n';
}

inline void appendPost(const fs::path& root, const Post& post) {
	std::lock_guard lock(postFileMutex);
	std::ofstream output(root / "posts.log", std::ios::app);
	output << post.id << ' ' << post.parent << ' ' << post.time << ' '
		   << std::quoted(post.author) << ' ' << std::quoted(post.title) << ' '
		   << std::quoted(post.body) << '\n';
}

inline void loadHistory(const fs::path& root) {
	// 整个加载过程持有聊天锁，避免服务启动时与首个请求并发修改容器。
	std::lock_guard lock(chatMutex);
	if (historyLoaded) return;
	std::ifstream input(root / "chat_history.log");
	Message m{}; int global{};
	while (input >> m.id >> m.room >> m.time >> global >> std::quoted(m.ip) >> std::quoted(m.author) >> std::quoted(m.text)) {
		// 旧记录的行尾为空，新记录的行尾保存 replyTo；解析失败时保持默认值 0。
		std::string tail; std::getline(input, tail); std::istringstream optional(tail);
		m.global = global != 0; m.replyTo = 0; optional >> m.replyTo;
		messages.push_back(m);
		nextMessageId = std::max(nextMessageId, m.id + 1);
	}
	std::ifstream postInput(root / "posts.log");
	Post post{};
	while (postInput >> post.id >> post.parent >> post.time >> std::quoted(post.author)
		>> std::quoted(post.title) >> std::quoted(post.body)) {
		posts.push_back(post);
		nextPostId = std::max(nextPostId, post.id + 1);
	}
	std::ifstream summaryInput(root / "summaries.log");
	Summary summary{};
	while (summaryInput >> summary.id >> summary.room >> summary.messageId >> summary.time
		>> std::quoted(summary.provider) >> std::quoted(summary.model) >> std::quoted(summary.content)) {
		summaries.push_back(summary);
		nextSummaryId = std::max(nextSummaryId, summary.id + 1);
	}
	historyLoaded = true;
}

// Windows 与 Linux 的线程安全本地时间函数参数顺序不同，在此统一封装。
// 导出失败时保留清零后的 tm，避免使用非线程安全的 std::localtime 静态缓冲区。
inline bool toLocalTime(std::time_t value, std::tm& local) {
#ifdef _WIN32
	return localtime_s(&local, &value) == 0;
#else
	return localtime_r(&value, &local) != nullptr;
#endif
}

inline std::string exportedHistory(std::size_t room, bool anonymous) {
	// 匿名导出按作者首次出现顺序生成“匿名用户01、02……”稳定别名。
	std::lock_guard lock(chatMutex);
	std::unordered_map<std::string, std::string> aliases;
	std::size_t nextAlias = 1;
	std::ostringstream out;
	out << "知栈聊天记录 - 房间 " << room << "\n\n";
	for (const auto& m : messages) {
		if (m.room != room) continue;
		std::string author = m.author;
		if (anonymous && m.ip != "system") {
			auto [it, inserted] = aliases.try_emplace(m.ip);
			if (inserted) {
				std::ostringstream name;
				name << "匿名用户" << std::setw(2) << std::setfill('0') << nextAlias++;
				it->second = name.str();
			}
			author = it->second;
		}
		std::time_t value = static_cast<std::time_t>(m.time);
		std::tm local{};
		toLocalTime(value, local);
		out << '[' << std::put_time(&local, "%Y-%m-%d %H:%M:%S") << "] " << author << "\n" << m.text << "\n\n";
	}
	return out.str();
}

inline fs::path writeHistoryExport(const fs::path& directory, std::size_t room, bool anonymous) {
	fs::create_directories(directory);
	const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	const std::string name = std::string(anonymous ? "anonymous_chat_" : "chat_") + std::to_string(room) + "_" + std::to_string(stamp) + ".txt";
	fs::path path = directory / name;
	std::ofstream output(path, std::ios::binary);
	output << "\xEF\xBB\xBF" << exportedHistory(room, anonymous);
	return path;
}

inline std::unordered_set<std::size_t> selectedIds(std::string_view body) {
	std::unordered_set<std::size_t> ids;
	std::istringstream input{std::string(body)};
	std::string part;
	while (std::getline(input, part, ',')) { try { ids.insert(std::stoull(part)); } catch (...) {} }
	return ids;
}

inline std::string requesterName(SocketHandle s, const fs::path& root, std::string_view target) {
	return adminAuthorized(target) ? "管理员" : visitorName(s, root);
}

inline ai::Config loadAiConfig(const fs::path& root) {
	// 加密配置文件优先于环境变量；密钥只在服务端使用，管理接口永不回传明文。
	ai::Config config = ai::environmentConfig();
	std::ifstream input(root / "ai_config.dat");
	std::string field, value;
	while (input >> field >> std::quoted(value)) {
		if (field == "provider") config.provider = value;
		else if (field == "base_url") config.baseUrl = value;
		else if (field == "model") config.model = value;
		else if (field == "api_key") config.apiKey = value;
	}
	return config;
}

inline bool safeAiBaseUrl(std::string_view url) {
	// 正式环境仅允许 HTTPS；本机 HTTP 例外用于离线 mock 或本地代理联调。
	return url.starts_with("https://") || url.starts_with("http://127.0.0.1") || url.starts_with("http://localhost");
}

inline bool saveAiConfig(const fs::path& root, const ai::Config& config) {
	const fs::path temporary = root / "ai_config.dat.tmp";
	std::ofstream output(temporary, std::ios::trunc);
	if (!output) return false;
	output << "provider " << std::quoted(config.provider) << '\n'
		<< "base_url " << std::quoted(config.baseUrl) << '\n'
		<< "model " << std::quoted(config.model) << '\n'
		<< "api_key " << std::quoted(config.apiKey) << '\n';
	output.close();
	if (!output.good()) return false;
#ifdef _WIN32
	return MoveFileExW(temporary.c_str(), (root / "ai_config.dat").c_str(),
		MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
#else
	std::error_code error;
	fs::rename(temporary, root / "ai_config.dat", error); // POSIX rename 可原子替换同文件系统中的目标。
	return !error;
#endif
}

inline std::string aiConfigJson(const fs::path& root) {
	const auto config = loadAiConfig(root);
	std::ostringstream json;
	json << R"({"provider":")" << jsonEscape(config.provider)
		 << R"(","baseUrl":")" << jsonEscape(config.baseUrl)
		 << R"(","model":")" << jsonEscape(config.model)
		 << R"(","hasKey":)" << (config.apiKey.empty() ? "false" : "true") << '}';
	return json.str();
}

inline std::string adminUsersJson(const fs::path& root) {
	struct User { std::size_t number{}; std::string ip; std::size_t count{}; long long lastActive{}; };
	std::unordered_map<std::string, User> users;
	{
		std::ifstream input(root / "visitors.txt");
		std::string ip; std::size_t number{};
		while (input >> ip >> number) users[ip] = {number, ip, 0, 0};
	}
	{
		std::lock_guard lock(chatMutex);
		for (const auto& message : messages) {
			if (message.ip == "system" || message.ip.empty()) continue;
			auto& user = users[message.ip];
			user.ip = message.ip;
			++user.count;
			user.lastActive = std::max(user.lastActive, message.time);
		}
	}
	loadMuted(root);
	std::unordered_set<std::string> muted;
	{ std::lock_guard lock(muteMutex); muted = mutedIps; }
	std::vector<User> ordered;
	for (auto& [ip, user] : users) ordered.push_back(std::move(user));
	std::sort(ordered.begin(), ordered.end(), [](const User& a, const User& b) {
		if (a.number && b.number) return a.number < b.number;
		if (a.number != b.number) return a.number != 0;
		return a.ip < b.ip;
	});
	std::ostringstream json; json << '['; bool first = true;
	for (const auto& user : ordered) {
		if (!first) json << ',';
		first = false;
		json << R"({"name":")" << (user.number ? "访客" + std::to_string(user.number) : "未登记访客")
			 << R"(","number":)" << user.number << R"(,"ip":")" << jsonEscape(user.ip)
			 << R"(","messageCount":)" << user.count << R"(,"lastActive":)" << user.lastActive
			 << R"(,"muted":)" << (muted.contains(user.ip) ? "true" : "false") << '}';
	}
	json << ']'; return json.str();
}

inline void appendSummary(const fs::path& root, const Summary& summary) {
	std::lock_guard lock(summaryFileMutex);
	std::ofstream output(root / "summaries.log", std::ios::app);
	output << summary.id << ' ' << summary.room << ' ' << summary.messageId << ' ' << summary.time << ' '
		   << std::quoted(summary.provider) << ' ' << std::quoted(summary.model) << ' '
		   << std::quoted(summary.content) << '\n';
}

inline bool replaceDataFile(const fs::path& temporary, const fs::path& destination) {
	std::error_code ec;
	fs::copy_file(temporary, destination, fs::copy_options::overwrite_existing, ec);
	if (ec) return false;
	fs::remove(temporary, ec);
	return !ec;
}

// 下列重写函数生成内存数据的完整快照；调用方必须已经持有 chatMutex。
inline bool rewritePosts(const fs::path& root) {
	std::lock_guard fileLock(postFileMutex);
	const fs::path temporary = root / "posts.log.tmp";
	std::ofstream output(temporary, std::ios::trunc);
	if (!output) return false;
	for (const auto& post : posts) {
		output << post.id << ' ' << post.parent << ' ' << post.time << ' '
			   << std::quoted(post.author) << ' ' << std::quoted(post.title) << ' '
			   << std::quoted(post.body) << '\n';
	}
	output.close();
	return output.good() && replaceDataFile(temporary, root / "posts.log");
}

inline bool rewriteHistory(const fs::path& root) {
	std::lock_guard fileLock(historyFileMutex);
	const fs::path temporary = root / "chat_history.log.tmp";
	std::ofstream output(temporary, std::ios::trunc);
	if (!output) return false;
	for (const auto& message : messages) {
		output << message.id << ' ' << message.room << ' ' << message.time << ' '
			   << (message.global ? 1 : 0) << ' ' << std::quoted(message.ip) << ' '
			   << std::quoted(message.author) << ' ' << std::quoted(message.text) << ' ' << message.replyTo << '\n';
	}
	output.close();
	return output.good() && replaceDataFile(temporary, root / "chat_history.log");
}

inline bool rewriteSummaries(const fs::path& root) {
	std::lock_guard fileLock(summaryFileMutex);
	const fs::path temporary = root / "summaries.log.tmp";
	std::ofstream output(temporary, std::ios::trunc);
	if (!output) return false;
	for (const auto& summary : summaries) {
		output << summary.id << ' ' << summary.room << ' ' << summary.messageId << ' ' << summary.time << ' '
			   << std::quoted(summary.provider) << ' ' << std::quoted(summary.model) << ' '
			   << std::quoted(summary.content) << '\n';
	}
	output.close();
	return output.good() && replaceDataFile(temporary, root / "summaries.log");
}

inline std::string pathUtf8(const fs::path& path) {
#ifdef _WIN32
	const std::wstring wide = path.filename().wstring();
	if (wide.empty()) return {};
	const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
	if (length <= 0) return {};
	std::string utf8(static_cast<std::size_t>(length), '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), length, nullptr, nullptr);
	return utf8;
#else
	return path.filename().string();
#endif
}

inline void writeLe16(std::ofstream& output, std::uint16_t value) {
	const std::array<char, 2> bytes{static_cast<char>(value), static_cast<char>(value >> 8)};
	output.write(bytes.data(), bytes.size());
}

inline void writeLe32(std::ofstream& output, std::uint32_t value) {
	const std::array<char, 4> bytes{static_cast<char>(value), static_cast<char>(value >> 8),
		static_cast<char>(value >> 16), static_cast<char>(value >> 24)};
	output.write(bytes.data(), bytes.size());
}

inline std::uint32_t fileCrc32(const fs::path& path, bool& ok) {
	std::ifstream input(path, std::ios::binary);
	if (!input) { ok = false; return 0; }
	std::uint32_t crc = 0xFFFFFFFFU;
	std::array<unsigned char, 65536> buffer{};
	while (input) {
		input.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
		for (std::streamsize i = 0; i < input.gcount(); ++i) {
			crc ^= buffer[static_cast<std::size_t>(i)];
			for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
		}
	}
	ok = input.eof();
	return crc ^ 0xFFFFFFFFU;
}

struct ZipEntry {
	fs::path source;
	std::string name;
	std::uint32_t crc{}, size{}, offset{};
};

// 直接生成“仅存储”ZIP，不依赖外部压缩程序。每个话题保留独立目录，
// 避免不同话题中的同名附件在下载包中互相覆盖。
inline fs::path zipTopicFiles(const fs::path& root, const std::unordered_set<std::size_t>& topicIds) {
	std::vector<ZipEntry> entries;
	for (const auto topicId : topicIds) {
		const fs::path directory = root / "chat_files" / std::to_string(topicId);
		std::error_code ec;
		if (!fs::is_directory(directory, ec)) continue;
		for (const auto& item : fs::directory_iterator(directory)) {
			if (!item.is_regular_file()) continue;
			const auto fileSize = item.file_size();
			const std::string fileName = pathUtf8(item.path());
			if (fileName.empty() || fileSize > 0xFFFFFFFFULL) return {};
			ZipEntry entry{item.path(), "topic_" + std::to_string(topicId) + "/" + fileName};
			entry.size = static_cast<std::uint32_t>(fileSize);
			bool crcOk = false;
			entry.crc = fileCrc32(entry.source, crcOk);
			if (!crcOk || entry.name.size() > 0xFFFFU) return {};
			entries.push_back(std::move(entry));
		}
	}
	if (entries.size() > 0xFFFFU) return {};
	const fs::path directory = root / "history_exports";
	std::error_code ec;
	fs::create_directories(directory, ec);
	if (ec) return {};
	const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	const fs::path archive = directory / ("topic_files_" + std::to_string(stamp) + ".zip");
	std::ofstream output(archive, std::ios::binary | std::ios::trunc);
	if (!output) return {};
	std::array<char, 65536> buffer{};
	for (auto& entry : entries) {
		const auto position = output.tellp();
		if (position < 0 || static_cast<unsigned long long>(position) > 0xFFFFFFFFULL) return {};
		entry.offset = static_cast<std::uint32_t>(position);
		writeLe32(output, 0x04034B50U); writeLe16(output, 20); writeLe16(output, 0x0800);
		writeLe16(output, 0); writeLe16(output, 0); writeLe16(output, 0);
		writeLe32(output, entry.crc); writeLe32(output, entry.size); writeLe32(output, entry.size);
		writeLe16(output, static_cast<std::uint16_t>(entry.name.size())); writeLe16(output, 0);
		output.write(entry.name.data(), static_cast<std::streamsize>(entry.name.size()));
		std::ifstream input(entry.source, std::ios::binary);
		while (input) { input.read(buffer.data(), buffer.size()); if (input.gcount() > 0) output.write(buffer.data(), input.gcount()); }
		if (!input.eof() || !output) return {};
	}
	const auto centralStartValue = output.tellp();
	if (centralStartValue < 0 || static_cast<unsigned long long>(centralStartValue) > 0xFFFFFFFFULL) return {};
	const auto centralStart = static_cast<std::uint32_t>(centralStartValue);
	for (const auto& entry : entries) {
		writeLe32(output, 0x02014B50U); writeLe16(output, 20); writeLe16(output, 20);
		writeLe16(output, 0x0800); writeLe16(output, 0); writeLe16(output, 0); writeLe16(output, 0);
		writeLe32(output, entry.crc); writeLe32(output, entry.size); writeLe32(output, entry.size);
		writeLe16(output, static_cast<std::uint16_t>(entry.name.size())); writeLe16(output, 0); writeLe16(output, 0);
		writeLe16(output, 0); writeLe16(output, 0); writeLe32(output, 0); writeLe32(output, entry.offset);
		output.write(entry.name.data(), static_cast<std::streamsize>(entry.name.size()));
	}
	const auto centralEndValue = output.tellp();
	if (centralEndValue < 0 || static_cast<unsigned long long>(centralEndValue) > 0xFFFFFFFFULL) return {};
	const auto centralSize = static_cast<std::uint32_t>(centralEndValue) - centralStart;
	writeLe32(output, 0x06054B50U); writeLe16(output, 0); writeLe16(output, 0);
	writeLe16(output, static_cast<std::uint16_t>(entries.size())); writeLe16(output, static_cast<std::uint16_t>(entries.size()));
	writeLe32(output, centralSize); writeLe32(output, centralStart); writeLe16(output, 0);
	output.close();
	if (!output.good()) { fs::remove(archive, ec); return {}; }
	return archive;
}

inline std::string selectedHistory(std::size_t room, const std::unordered_set<std::size_t>& ids, bool anonymous) {
	std::lock_guard lock(chatMutex);
	std::unordered_map<std::string, std::string> aliases;
	std::size_t nextAlias = 1;
	std::ostringstream out;
	out << "知栈已选聊天记录 - 房间 " << room << "\n\n";
	for (const auto& m : messages) {
		if (!ids.contains(m.id) || m.room != room) continue;
		std::string author = m.author;
		if (anonymous && m.ip != "system") {
			auto [it, inserted] = aliases.try_emplace(m.ip);
			if (inserted) it->second = "匿名用户" + std::to_string(nextAlias++);
			author = it->second;
		}
		std::time_t value = static_cast<std::time_t>(m.time);
		std::tm local{};
		toLocalTime(value, local);
		out << '[' << std::put_time(&local, "%Y-%m-%d %H:%M:%S") << "] " << author << "\n" << m.text << "\n\n";
	}
	return out.str();
}

inline fs::path writeSelectedExport(const fs::path& directory, std::size_t room, const std::unordered_set<std::size_t>& ids, bool anonymous, std::string_view prefix) {
	fs::create_directories(directory);
	const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	fs::path path = directory / (std::string(prefix) + std::to_string(room) + "_" + std::to_string(stamp) + ".txt");
	std::ofstream output(path, std::ios::binary);
	output << "\xEF\xBB\xBF" << selectedHistory(room, ids, anonymous);
	return path;
}

inline std::string forumLikeKey(std::size_t postId, std::string_view ip) {
	return std::to_string(postId) + "\n" + std::string(ip);
}

inline void loadForum(const fs::path& root) {
	// 帖子、评论和点赞分别读取，三者共享 forumMutex，保证统计结果一致。
	std::lock_guard lock(forumMutex);
	if (forumLoaded) return;
	{
		std::ifstream input(root / "forum_posts.log"); ForumPost post{};
		while (input >> post.id >> post.created >> post.updated >> std::quoted(post.authorId) >> std::quoted(post.author)
			>> std::quoted(post.authorIp) >> std::quoted(post.title) >> std::quoted(post.body)) {
			// roomId 是后续新增字段，因此服务器上的旧帖子记录允许缺少该字段。
			std::string tail; std::getline(input, tail); std::istringstream optional(tail);
			post.roomId = 0; optional >> post.roomId;
			forumPosts.push_back(post); nextForumPostId = std::max(nextForumPostId, post.id + 1);
		}
	}
	{
		std::ifstream input(root / "forum_comments.log"); ForumComment comment{};
		while (input >> comment.id >> comment.postId >> comment.parentId >> comment.time >> std::quoted(comment.authorId)
			>> std::quoted(comment.author) >> std::quoted(comment.authorIp) >> std::quoted(comment.body)) {
			forumComments.push_back(comment); nextForumCommentId = std::max(nextForumCommentId, comment.id + 1);
		}
	}
	{
		std::ifstream input(root / "forum_likes.log"); std::size_t postId{}; std::string ip;
		while (input >> postId >> std::quoted(ip)) forumLikes.insert(forumLikeKey(postId, ip));
	}
	forumLoaded = true;
}

inline void appendForumPost(const fs::path& root, const ForumPost& post) {
	std::lock_guard lock(forumFileMutex); std::ofstream output(root / "forum_posts.log", std::ios::app);
	output << post.id << ' ' << post.created << ' ' << post.updated << ' ' << std::quoted(post.authorId) << ' '
		<< std::quoted(post.author) << ' ' << std::quoted(post.authorIp) << ' ' << std::quoted(post.title) << ' ' << std::quoted(post.body) << ' ' << post.roomId << '\n';
}

inline void appendForumComment(const fs::path& root, const ForumComment& comment) {
	std::lock_guard lock(forumFileMutex); std::ofstream output(root / "forum_comments.log", std::ios::app);
	output << comment.id << ' ' << comment.postId << ' ' << comment.parentId << ' ' << comment.time << ' '
		<< std::quoted(comment.authorId) << ' ' << std::quoted(comment.author) << ' ' << std::quoted(comment.authorIp) << ' '
		<< std::quoted(comment.body) << '\n';
}

inline bool rewriteForumPosts(const fs::path& root) {
	std::lock_guard fileLock(forumFileMutex); const fs::path temporary = root / "forum_posts.log.tmp";
	std::ofstream output(temporary, std::ios::trunc); if (!output) return false;
	for (const auto& post : forumPosts) output << post.id << ' ' << post.created << ' ' << post.updated << ' '
		<< std::quoted(post.authorId) << ' ' << std::quoted(post.author) << ' ' << std::quoted(post.authorIp) << ' '
		<< std::quoted(post.title) << ' ' << std::quoted(post.body) << ' ' << post.roomId << '\n';
	output.close();
	return output.good() && replaceDataFile(temporary, root / "forum_posts.log");
}

inline bool rewriteForumLikes(const fs::path& root) {
	std::lock_guard fileLock(forumFileMutex); const fs::path temporary = root / "forum_likes.log.tmp";
	std::ofstream output(temporary, std::ios::trunc); if (!output) return false;
	for (const auto& key : forumLikes) {
		const auto separator = key.find('\n'); if (separator == key.npos) continue;
		output << key.substr(0, separator) << ' ' << std::quoted(key.substr(separator + 1)) << '\n';
	}
	output.close();
	return output.good() && replaceDataFile(temporary, root / "forum_likes.log");
}

inline std::string forumPostsJson(std::string_view viewerIp) {
	// 列表同时返回点赞总数和当前访问者是否已点赞，前端无需额外逐帖查询。
	std::lock_guard lock(forumMutex); auto sorted = forumPosts;
	std::sort(sorted.begin(), sorted.end(), [](const ForumPost& a, const ForumPost& b) { return a.updated > b.updated || (a.updated == b.updated && a.id > b.id); });
	std::ostringstream json; json << '['; bool first = true;
	for (const auto& post : sorted) {
		std::size_t comments = 0, likes = 0;
		for (const auto& comment : forumComments) if (comment.postId == post.id) ++comments;
		const auto prefix = std::to_string(post.id) + "\n";
		for (const auto& key : forumLikes) if (key.starts_with(prefix)) ++likes;
		if (!first) json << ',';
		first = false;
		json << R"({"postId":)" << post.id << R"(,"authorId":")" << jsonEscape(post.authorId)
			 << R"(","author":")" << jsonEscape(post.author) << R"(","title":")" << jsonEscape(post.title)
			 << R"(","body":")" << jsonEscape(post.body) << R"(","created":)" << post.created
			 << R"(,"updated":)" << post.updated << R"(,"roomId":)" << post.roomId << R"(,"commentCount":)" << comments << R"(,"likeCount":)" << likes
			 << R"(,"liked":)" << (forumLikes.contains(forumLikeKey(post.id, viewerIp)) ? "true" : "false") << '}';
	}
	json << ']'; return json.str();
}

inline std::string forumPostJson(std::size_t postId, std::string_view viewerIp) {
	std::lock_guard lock(forumMutex);
	const auto found = std::find_if(forumPosts.begin(), forumPosts.end(), [postId](const ForumPost& post) { return post.id == postId; });
	if (found == forumPosts.end()) return {};
	std::size_t likes = 0; const auto prefix = std::to_string(postId) + "\n";
	for (const auto& key : forumLikes) if (key.starts_with(prefix)) ++likes;
	std::ostringstream json;
	json << R"({"post":{"postId":)" << found->id << R"(,"authorId":")" << jsonEscape(found->authorId)
		 << R"(","author":")" << jsonEscape(found->author) << R"(","title":")" << jsonEscape(found->title)
		 << R"(","body":")" << jsonEscape(found->body) << R"(","created":)" << found->created
		 << R"(,"updated":)" << found->updated << R"(,"roomId":)" << found->roomId << R"(,"likeCount":)" << likes << R"(,"liked":)"
		 << (forumLikes.contains(forumLikeKey(postId, viewerIp)) ? "true" : "false") << R"(},"comments":[)";
	bool first = true;
	for (const auto& comment : forumComments) {
		if (comment.postId != postId) continue;
		if (!first) json << ',';
		first = false;
		json << R"({"commentId":)" << comment.id << R"(,"postId":)" << comment.postId << R"(,"parentId":)" << comment.parentId
			 << R"(,"authorId":")" << jsonEscape(comment.authorId) << R"(","author":")" << jsonEscape(comment.author)
			 << R"(","body":")" << jsonEscape(comment.body) << R"(","time":)" << comment.time << '}';
	}
	json << "]}"; return json.str();
}

struct TopicContextSnapshot {
	bool exists{};
	std::size_t messageId{};
	std::size_t messageCount{};
	std::string text;
};

inline TopicContextSnapshot topicContextSnapshot(std::size_t room) {
	// AI 只读取当前话题，按时间从新到旧选取不超过上限的上下文，
	// 再恢复为正序交给模型，既控制请求大小又保留最近讨论重点。
	std::lock_guard lock(chatMutex);
	const auto topic = std::find_if(posts.begin(), posts.end(), [room](const Post& post) { return post.id == room; });
	if (topic == posts.end()) return {};
	std::size_t limit = 30000;
	try { limit = std::stoull(ai::environment(L"CHAT_AI_MAX_CONTEXT_CHARS", "30000")); } catch (...) {}
	limit = std::clamp<std::size_t>(limit, 5000, 100000);
	std::vector<std::string> lines;
	std::size_t latestMessageId = 0;
	for (const auto& message : messages) {
		if (message.room != room || message.author == "AI总结") continue;
		latestMessageId = std::max(latestMessageId, message.id);
		lines.push_back("[" + message.author + "] " + message.text);
	}
	std::vector<std::string> selected;
	std::size_t used = 0;
	for (auto iterator = lines.rbegin(); iterator != lines.rend(); ++iterator) {
		if (!selected.empty() && used + iterator->size() + 1 > limit) break;
		selected.push_back(*iterator);
		used += iterator->size() + 1;
	}
	std::reverse(selected.begin(), selected.end());
	std::ostringstream context;
	context << "话题标题：" << topic->title << "\n";
	if (!topic->body.empty()) context << "初始说明：" << topic->body << "\n";
	context << "消息数量：" << lines.size() << "\n\n聊天与附件记录：\n";
	if (selected.empty()) context << "（暂无聊天消息）\n";
	else for (const auto& line : selected) context << line << '\n';
	return {true, latestMessageId, lines.size(), context.str()};
}

// 单个连接的 HTTP 路由入口。所有写接口在此完成参数校验、权限检查、
// 内存更新和持久化，避免前端绕过数据隔离规则。
inline void handle(SocketHandle s, const fs::path& root) {
	Request r;
	if (!readRequest(s, r, root)) {
		response(s, 400, "Bad Request", "application/json", R"({"error":"请求无效或文件过大"})");
		return;
	}
	fs::path uploads = root / "uploads";
	fs::create_directories(uploads);
	fs::path pending = root / "pending";
	fs::create_directories(pending);
	loadHistory(root);
	loadForum(root);

	if (r.method == "GET" && (r.target == "/" || r.target == "/index.html")) {
		if (!fileResponse(s, root / "index.html"))
			response(s, 500, "Error", "text/plain", "index.html not found");
		return;
	}
	if (r.method == "GET" && r.target == "/admin.html") {
		if (!fileResponse(s, root / "admin.html")) response(s, 500, "Error", "text/plain", "admin.html not found");
		return;
	}
	if (r.method == "GET" && (r.target == "/forum" || r.target == "/forum.html" || r.target.starts_with("/forum.html?"))) {
		if (!fileResponse(s, root / "forum.html")) response(s, 500, "Error", "text/plain", "forum.html not found");
		return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/admin/login?")) {
		if (!adminPasswordValid(root, trim(queryValue(r.target, "user")), trim(r.body))) {
			response(s, 401, "Unauthorized", "application/json", R"({"error":"invalid credentials"})"); return;
		}
		response(s, 200, "OK", "application/json", std::string(R"({"token":")") + createAdminToken() + R"("})");
		return;
	}
	if (r.target.starts_with("/api/admin/") && !adminAuthorized(r.target)) {
		response(s, 401, "Unauthorized", "application/json", R"({"error":"unauthorized"})"); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/admin/files?")) {
		response(s, 200, "OK", "application/json; charset=utf-8", listJson(pending)); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/admin/file?")) {
		auto name = safeName(queryValue(r.target, "name"));
		if (!name.empty() && fileResponse(s, pending / utf8Path(name), encodeUrl(name))) return;
		response(s, 404, "Not Found", "text/plain", "File not found"); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/admin/messages?")) {
		response(s, 200, "OK", "application/json; charset=utf-8", adminMessagesJson(root)); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/admin/users?")) {
		response(s, 200, "OK", "application/json; charset=utf-8", adminUsersJson(root)); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/admin/ai-config?")) {
		response(s, 200, "OK", "application/json; charset=utf-8", aiConfigJson(root)); return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/admin/ai-config?")) {
		auto config = loadAiConfig(root);
		const auto provider = trim(formValue(r.body, "provider"));
		const auto baseUrl = trim(formValue(r.body, "baseUrl"));
		const auto model = trim(formValue(r.body, "model"));
		const auto apiKey = trim(formValue(r.body, "apiKey"));
		const bool clearKey = formValue(r.body, "clearKey") == "1";
		if (provider.empty() || provider.size() > 40 || baseUrl.size() > 500 || model.empty() || model.size() > 160 || !safeAiBaseUrl(baseUrl)) {
			response(s, 400, "Bad Request", "application/json; charset=utf-8", R"({"error":"API 配置无效；公网接口必须使用 HTTPS"})"); return;
		}
		config.provider = provider; config.baseUrl = baseUrl; config.model = model;
		if (!apiKey.empty()) config.apiKey = apiKey;
		else if (clearKey) config.apiKey.clear();
		if (!saveAiConfig(root, config)) { response(s, 500, "Error", "application/json", R"({"error":"配置保存失败"})"); return; }
		response(s, 200, "OK", "application/json; charset=utf-8", aiConfigJson(root)); return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/admin/ai-test?")) {
		auto provider = ai::createProvider(loadAiConfig(root));
		const auto result = provider->summarize("你是 API 连通性测试助手。", "只回复：连接成功");
		if (!result.ok) { response(s, result.status >= 400 && result.status <= 599 ? result.status : 502, "AI Error", "application/json; charset=utf-8", std::string(R"({"error":")") + jsonEscape(result.error) + R"("})"); return; }
		response(s, 200, "OK", "application/json; charset=utf-8", std::string(R"({"ok":true,"provider":")") + jsonEscape(provider->name()) + R"(","model":")" + jsonEscape(provider->model()) + R"(","reply":")" + jsonEscape(result.content) + R"("})"); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/admin/history?")) {
		const fs::path history = root / "chat_history.log";
		if (!fs::exists(history)) { std::ofstream create(history); }
		if (fileResponse(s, history, "chat_history.log")) return;
		response(s, 500, "Error", "text/plain", "history unavailable"); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/admin/reports?")) {
		fs::path reports = root / "reports";
		fs::create_directories(reports);
		response(s, 200, "OK", "application/json; charset=utf-8", listJson(reports)); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/admin/report?")) {
		auto name = safeName(queryValue(r.target, "name"));
		if (!name.empty() && fileResponse(s, root / "reports" / utf8Path(name))) return;
		response(s, 404, "Not Found", "text/plain", "Report not found"); return;
	}
	if (r.method == "POST" && (r.target.starts_with("/api/admin/mute?") || r.target.starts_with("/api/admin/unmute?"))) {
		auto ip = queryValue(r.target, "ip");
		if (ip.empty() || ip == "unknown") { response(s, 400, "Bad Request", "application/json", R"({"error":"invalid ip"})"); return; }
		loadMuted(root);
		{
			std::lock_guard lock(muteMutex);
			if (r.target.starts_with("/api/admin/mute?")) mutedIps.insert(ip); else mutedIps.erase(ip);
			saveMuted(root);
		}
		response(s, 200, "OK", "application/json", R"({"ok":true})"); return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/admin/approve?")) {
		auto name = safeName(queryValue(r.target, "name"));
		fs::path source = pending / utf8Path(name), destination = uploads / utf8Path(name);
		if (name.empty() || !fs::is_regular_file(source)) { response(s, 404, "Not Found", "application/json", R"({"error":"file not found"})"); return; }
		std::error_code ec;
		fs::rename(source, destination, ec);
		if (ec) { ec.clear(); fs::copy_file(source, destination, fs::copy_options::overwrite_existing, ec); if (!ec) fs::remove(source); }
		if (ec) { response(s, 500, "Error", "application/json", R"({"error":"approve failed"})"); return; }
		auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		Message approved;
		{ std::lock_guard lock(chatMutex); approved = {nextMessageId++, 0, "文件共享", std::string("审核通过并共享：") + name, "system", now, true}; messages.push_back(approved); }
		appendHistory(root, approved);
		response(s, 200, "OK", "application/json", R"({"ok":true})"); return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/admin/reject?")) {
		auto name = safeName(queryValue(r.target, "name"));
		std::error_code ec;
		if (name.empty() || !fs::remove(pending / utf8Path(name), ec) || ec) { response(s, 404, "Not Found", "application/json", R"({"error":"file not found"})"); return; }
		response(s, 200, "OK", "application/json", R"({"ok":true})"); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/forum/posts")) {
		response(s, 200, "OK", "application/json; charset=utf-8", forumPostsJson(clientIp(s))); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/forum/post?")) {
		std::size_t postId = 0; try { postId = std::stoull(queryValue(r.target, "id")); } catch (...) {}
		const auto json = forumPostJson(postId, clientIp(s));
		if (json.empty()) response(s, 404, "Not Found", "application/json", R"({"error":"post not found"})");
		else response(s, 200, "OK", "application/json; charset=utf-8", json);
		return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/forum/posts")) {
		const auto title = trim(formValue(r.body, "title")); const auto body = trim(formValue(r.body, "body"));
		const auto ip = clientIp(s); const bool admin = adminAuthorized(r.target);
		if (title.empty() || title.size() > 160 || body.empty() || body.size() > 20000) { response(s, 400, "Bad Request", "application/json", R"({"error":"invalid post"})"); return; }
		if (!admin && isMuted(root, ip)) { response(s, 403, "Forbidden", "application/json", R"({"error":"muted"})"); return; }
		const auto author = requesterName(s, root, r.target); const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		std::size_t postId{};
		{ std::lock_guard lock(forumMutex); postId = nextForumPostId++; }
		Post topic; Message topicMessage;
		// 创建关联话题和首条消息时只持有聊天锁。论坛锁与聊天锁不交叉持有，
		// 可避免论坛请求和聊天请求并发执行时因锁顺序不一致造成死锁。
		{
			std::lock_guard lock(chatMutex);
			topic = {nextPostId++, 0, title, author, "论坛帖子 #" + std::to_string(postId) + " 的讨论话题", now};
			topicMessage = {nextMessageId++, topic.id, author,
				"发布了帖子：" + title + "\n" + body + "\n/forum.html?post=" + std::to_string(postId), ip, now, false, 0};
			posts.push_back(topic); messages.push_back(topicMessage);
		}
		ForumPost created{postId, author, author, ip, title, body, now, now, topic.id};
		{ std::lock_guard lock(forumMutex); forumPosts.push_back(created); }
		appendForumPost(root, created);
		appendPost(root, topic); appendHistory(root, topicMessage);
		response(s, 201, "Created", "application/json", std::string(R"({"ok":true,"postId":)") + std::to_string(created.id)
			+ R"(,"roomId":)" + std::to_string(created.roomId) + '}'); return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/forum/comments?")) {
		std::size_t postId = 0, parentId = 0;
		try { postId = std::stoull(queryValue(r.target, "post")); } catch (...) {}
		try { parentId = std::stoull(queryValue(r.target, "parent")); } catch (...) {}
		const auto body = trim(r.body); const auto ip = clientIp(s); const bool admin = adminAuthorized(r.target);
		if (body.empty() || body.size() > 4000) { response(s, 400, "Bad Request", "application/json", R"({"error":"invalid comment"})"); return; }
		if (!admin && isMuted(root, ip)) { response(s, 403, "Forbidden", "application/json", R"({"error":"muted"})"); return; }
		const auto author = requesterName(s, root, r.target); const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		ForumComment created; bool exists = false, validParent = parentId == 0;
		{
			std::lock_guard lock(forumMutex);
			auto post = std::find_if(forumPosts.begin(), forumPosts.end(), [postId](const ForumPost& item) { return item.id == postId; });
			exists = post != forumPosts.end();
			if (parentId != 0) validParent = std::any_of(forumComments.begin(), forumComments.end(), [postId, parentId](const ForumComment& item) { return item.postId == postId && item.id == parentId; });
			if (exists && validParent) { created = {nextForumCommentId++, postId, parentId, author, author, ip, body, now}; forumComments.push_back(created); post->updated = now; }
		}
		if (!exists) { response(s, 404, "Not Found", "application/json", R"({"error":"post not found"})"); return; }
		if (!validParent) { response(s, 400, "Bad Request", "application/json", R"({"error":"parent comment not found"})"); return; }
		appendForumComment(root, created); { std::lock_guard lock(forumMutex); rewriteForumPosts(root); }
		response(s, 201, "Created", "application/json", std::string(R"({"ok":true,"commentId":)") + std::to_string(created.id) + '}'); return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/forum/like?")) {
		std::size_t postId = 0; try { postId = std::stoull(queryValue(r.target, "post")); } catch (...) {}
		const auto ip = clientIp(s); bool liked = false; std::size_t count = 0; bool exists = false;
		{
			std::lock_guard lock(forumMutex);
			exists = std::any_of(forumPosts.begin(), forumPosts.end(), [postId](const ForumPost& item) { return item.id == postId; });
			if (exists) { const auto key = forumLikeKey(postId, ip); if (forumLikes.erase(key) == 0) { forumLikes.insert(key); liked = true; } const auto prefix = std::to_string(postId) + "\n"; for (const auto& item : forumLikes) if (item.starts_with(prefix)) ++count; rewriteForumLikes(root); }
		}
		if (!exists) { response(s, 404, "Not Found", "application/json", R"({"error":"post not found"})"); return; }
		response(s, 200, "OK", "application/json", std::string(R"({"ok":true,"liked":)") + (liked ? "true" : "false") + R"(,"likeCount":)" + std::to_string(count) + '}'); return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/visitor")) {
		if (adminAuthorized(r.target)) response(s, 200, "OK", "application/json; charset=utf-8", std::string(R"({"name":"管理员","number":0,"ip":")") + jsonEscape(clientIp(s)) + R"(","role":"admin"})");
		else response(s, 200, "OK", "application/json; charset=utf-8", visitorJson(s, root));
		return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/posts")) {
		response(s, 200, "OK", "application/json; charset=utf-8", postsJson());
		return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/summaries?")) {
		std::size_t room = 0;
		try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		response(s, 200, "OK", "application/json; charset=utf-8", summariesJson(room));
		return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/topic/context?")) {
		std::size_t room = 0;
		try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		const auto snapshot = topicContextSnapshot(room);
		if (!snapshot.exists) { response(s, 404, "Not Found", "application/json", R"({"error":"topic not found"})"); return; }
		std::ostringstream json;
		json << R"({"room":)" << room << R"(,"messageId":)" << snapshot.messageId
			 << R"(,"messageCount":)" << snapshot.messageCount << R"(,"context":")" << jsonEscape(snapshot.text) << R"("})";
		response(s, 200, "OK", "application/json; charset=utf-8", json.str());
		return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/summaries/generate?")) {
		std::size_t room = 0;
		try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		const auto snapshot = topicContextSnapshot(room);
		if (!snapshot.exists) { response(s, 404, "Not Found", "application/json", R"({"error":"topic not found"})"); return; }
		{
			std::lock_guard lock(chatMutex);
			const auto previous = std::find_if(summaries.rbegin(), summaries.rend(), [room](const Summary& summary) { return summary.room == room; });
			if (previous != summaries.rend() && previous->messageId == snapshot.messageId) {
				response(s, 409, "Conflict", "application/json; charset=utf-8", R"({"error":"当前话题没有新内容，无需重复总结"})"); return;
			}
		}
		const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		{
			std::lock_guard lock(aiMutex);
			long long minimumInterval = 10;
			try { minimumInterval = std::stoll(ai::environment(L"CHAT_AI_MIN_INTERVAL_SECONDS", "10")); } catch (...) {}
			minimumInterval = std::clamp<long long>(minimumInterval, 0, 3600);
			if (aiLastAttempt[room] + minimumInterval > now) { response(s, 429, "Too Many Requests", "application/json", R"({"error":"请稍后再试"})"); return; }
			aiLastAttempt[room] = now;
		}
		auto provider = ai::createProvider(loadAiConfig(root));
		const std::string systemPrompt =
			"你是话题知识整理助手。请仅根据给出的当前话题上下文生成中文阶段性总结，不要虚构。"
			"使用清晰的 Markdown，必须包含：话题概览、已有信息、当前结论、未解决问题、后续建议。"
			"附件和图片若只有文件名，请说明已提供该资料但不要猜测其内容。";
		const auto result = provider->summarize(systemPrompt, snapshot.text);
		if (!result.ok) {
			const int status = result.status >= 400 && result.status <= 599 ? result.status : 502;
			response(s, status, "AI Error", "application/json; charset=utf-8",
				std::string(R"({"error":")") + jsonEscape(result.error) + R"("})");
			return;
		}
		Summary generated;
		Message summaryMessage;
		{
			std::lock_guard lock(chatMutex);
			generated = {nextSummaryId++, room, snapshot.messageId, result.content, provider->name(), provider->model(), now};
			summaries.push_back(generated);
			summaryMessage = {nextMessageId++, room, "AI总结", result.content, "system", now, false};
			messages.push_back(summaryMessage);
		}
		appendSummary(root, generated);
		appendHistory(root, summaryMessage);
		std::ostringstream json;
		json << R"({"ok":true,"id":)" << generated.id << R"(,"messageId":)" << generated.messageId
			 << R"(,"content":")" << jsonEscape(generated.content) << R"(","provider":")"
			 << jsonEscape(generated.provider) << R"(","model":")" << jsonEscape(generated.model)
			 << R"(","time":)" << generated.time << '}';
		response(s, 201, "Created", "application/json; charset=utf-8", json.str());
		return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/topics/download-files")) {
		const auto requested = selectedIds(r.body);
		std::unordered_set<std::size_t> topicIds;
		{
			std::lock_guard lock(chatMutex);
			for (const auto id : requested) {
				const auto selected = std::find_if(posts.begin(), posts.end(), [id](const Post& post) { return post.id == id; });
				if (selected == posts.end()) continue;
				topicIds.insert(id);
				if (selected->parent == 0) {
					for (const auto& post : posts) if (post.parent == id) topicIds.insert(post.id);
				}
			}
		}
		if (topicIds.empty()) { response(s, 400, "Bad Request", "application/json", R"({"error":"no valid topics"})"); return; }
		const fs::path archive = zipTopicFiles(root, topicIds);
		if (archive.empty()) { response(s, 500, "Error", "application/json", R"({"error":"archive failed"})"); return; }
		const bool sent = fileResponse(s, archive, archive.filename().string());
		std::error_code ec;
		fs::remove(archive, ec);
		if (!sent) response(s, 500, "Error", "application/json", R"({"error":"download failed"})");
		return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/topics/delete")) {
		const auto requested = selectedIds(r.body);
		const bool adminRequest = adminAuthorized(r.target);
		const auto requester = requesterName(s, root, r.target);
		std::unordered_set<std::size_t> topicIds;
		bool saved = false;
		bool forbidden = false;
		{
			std::lock_guard lock(chatMutex);
			for (const auto id : requested) {
				const auto selected = std::find_if(posts.begin(), posts.end(), [id](const Post& post) { return post.id == id; });
				if (selected == posts.end()) continue;
				if (!adminRequest && selected->author != requester) { forbidden = true; break; }
				topicIds.insert(id);
				if (selected->parent == 0) {
					for (const auto& post : posts) if (post.parent == id) topicIds.insert(post.id);
				}
			}
			if (!forbidden && !topicIds.empty()) {
				std::erase_if(posts, [&topicIds](const Post& post) { return topicIds.contains(post.id); });
				std::erase_if(messages, [&topicIds](const Message& message) { return topicIds.contains(message.room); });
				std::erase_if(summaries, [&topicIds](const Summary& summary) { return topicIds.contains(summary.room); });
				saved = rewritePosts(root) && rewriteHistory(root) && rewriteSummaries(root);
			}
		}
		if (forbidden) { response(s, 403, "Forbidden", "application/json", R"({"error":"only the topic owner can delete it"})"); return; }
		if (topicIds.empty()) { response(s, 400, "Bad Request", "application/json", R"({"error":"no valid topics"})"); return; }
		if (!saved) { response(s, 500, "Error", "application/json", R"({"error":"delete persistence failed"})"); return; }
		for (const auto id : topicIds) {
			std::error_code ec;
			fs::remove_all(root / "chat_files" / std::to_string(id), ec);
		}
		response(s, 200, "OK", "application/json", R"({"ok":true})");
		return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/history/download?")) {
		std::size_t room = 0;
		try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		auto path = writeHistoryExport(root / "history_exports", room, false);
		if (fileResponse(s, path, path.filename().string())) return;
		response(s, 500, "Error", "text/plain", "export failed"); return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/history/share?")) {
		std::size_t room = 0;
		try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		auto path = writeHistoryExport(pending, room, true);
		if (!fs::is_regular_file(path)) { response(s, 500, "Error", "application/json", R"({"error":"export failed"})"); return; }
		response(s, 202, "Accepted", "application/json", std::string(R"({"ok":true,"name":")") + jsonEscape(path.filename().string()) + R"("})");
		return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/history/share-selected?")) {
		std::size_t room = 0; try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		auto ids = selectedIds(r.body);
		if (ids.empty()) { response(s, 400, "Bad Request", "application/json", R"({"error":"nothing selected"})"); return; }
		auto path = writeSelectedExport(pending, room, ids, true, "anonymous_selected_");
		response(s, 202, "Accepted", "application/json", std::string(R"({"ok":true,"name":")") + jsonEscape(path.filename().string()) + R"("})"); return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/report?")) {
		std::size_t room = 0; try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		auto ids = selectedIds(r.body);
		if (ids.empty()) { response(s, 400, "Bad Request", "application/json", R"({"error":"nothing selected"})"); return; }
		auto path = writeSelectedExport(root / "reports", room, ids, false, "report_");
		std::ofstream meta(path, std::ios::app); meta << "\n举报者IP：" << clientIp(s) << "\n";
		response(s, 201, "Created", "application/json", R"({"ok":true})"); return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/posts?")) {
		auto author = requesterName(s, root, r.target);
		const auto postIp = clientIp(s);
		auto title = trim(queryValue(r.target, "title"));
		auto body = trim(r.body);
		std::size_t parent = 0;
		try { parent = std::stoull(queryValue(r.target, "parent")); } catch (...) {}
		if (author.empty() || author.size() > 40 || title.empty() || title.size() > 120 || body.size() > 5000) {
			response(s, 400, "Bad Request", "application/json", R"({"error":"invalid post"})");
			return;
		}
		if (!adminAuthorized(r.target) && isMuted(root, postIp)) { response(s, 403, "Forbidden", "application/json", R"({"error":"muted"})"); return; }
		if (parent != 0) {
			std::lock_guard lock(chatMutex);
			const auto found = std::find_if(posts.begin(), posts.end(), [parent](const Post& post) {
				return post.id == parent && post.parent == 0;
			});
			if (found == posts.end()) {
				response(s, 400, "Bad Request", "application/json", R"({"error":"invalid parent topic"})");
				return;
			}
		}
		auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		std::size_t id;
		Post createdPost;
		Message firstMessage;
		const bool hasFirstMessage = !body.empty();
		{
			std::lock_guard lock(chatMutex);
			id = nextPostId++;
			createdPost = {id, parent, title, author, body, now};
			posts.push_back(createdPost);
			if (hasFirstMessage) {
				firstMessage = {nextMessageId++, id, author, body, postIp, now, false};
				messages.push_back(firstMessage);
			}
		}
		appendPost(root, createdPost);
		if (hasFirstMessage) appendHistory(root, firstMessage);
		std::ostringstream result;
		result << R"({"ok":true,"id":)" << id << '}';
		response(s, 201, "Created", "application/json", result.str());
		return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/messages?")) {
		std::size_t room = 0, after = 0;
		try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		try { after = std::stoull(queryValue(r.target, "after")); } catch (...) {}
		response(s, 200, "OK", "application/json; charset=utf-8", messagesJson(room, after));
		return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/messages?")) {
		auto author = requesterName(s, root, r.target);
		auto text = trim(r.body);
		const auto ip = clientIp(s);
		std::size_t room = 0, replyTo = 0;
		try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		try { replyTo = std::stoull(queryValue(r.target, "reply")); } catch (...) {}
		if (!roomExists(room)) { response(s, 404, "Not Found", "application/json", R"({"error":"topic not found"})"); return; }
		if (author.empty() || author.size() > 40 || text.empty() || text.size() > 2000) {
			response(s, 400, "Bad Request", "application/json", R"({"error":"invalid message"})");
			return;
		}
		if (!adminAuthorized(r.target) && isMuted(root, ip)) {
			response(s, 403, "Forbidden", "application/json", R"({"error":"muted"})");
			return;
		}
		auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		Message sent;
		{
			std::lock_guard lock(chatMutex);
			// 回复关系只能发生在同一话题内。即使客户端提交了其他话题中真实存在的
			// 消息编号，也必须拒绝，避免跨话题泄露引用内容。
			if (replyTo != 0 && !std::any_of(messages.begin(), messages.end(), [room, replyTo](const Message& item) { return item.id == replyTo && item.room == room; })) {
				response(s, 400, "Bad Request", "application/json", R"({"error":"reply message not found"})"); return;
			}
			sent = {nextMessageId++, room, author, text, ip, now, false, replyTo};
			messages.push_back(sent);
			if (messages.size() > 1000) messages.erase(messages.begin(), messages.begin() + 200);
		}
		appendHistory(root, sent);
		response(s, 201, "Created", "application/json", R"({"ok":true})");
		return;
	}
	if (r.method == "GET" && r.target == "/api/files") {
		response(s, 200, "OK", "application/json; charset=utf-8", listJson(uploads));
		return;
	}
	if (r.method == "POST" && r.target.starts_with("/api/post-upload?")) {
		std::size_t room = 0, replyTo = 0;
		try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		try { replyTo = std::stoull(queryValue(r.target, "reply")); } catch (...) {}
		auto name = safeName(queryValue(r.target, "name"));
		auto caption = trim(queryValue(r.target, "caption"));
		const auto ip = clientIp(s);
		if (name.empty() || caption.size() > 2000) { response(s, 400, "Bad Request", "application/json", R"({"error":"invalid chat file"})"); return; }
		if (!roomExists(room)) { response(s, 404, "Not Found", "application/json", R"({"error":"topic not found"})"); return; }
		if (replyTo != 0) {
			std::lock_guard lock(chatMutex);
			if (!std::any_of(messages.begin(), messages.end(), [room, replyTo](const Message& item) { return item.id == replyTo && item.room == room; })) {
				response(s, 400, "Bad Request", "application/json", R"({"error":"reply message not found"})"); return;
			}
		}
		if (!adminAuthorized(r.target) && isMuted(root, ip)) { response(s, 403, "Forbidden", "application/json", R"({"error":"muted"})"); return; }
		const fs::path fileName = utf8Path(name);
		if (fileName.empty() || !commitUpload(r, root / "chat_files" / std::to_string(room) / fileName)) {
			response(s, 500, "Error", "application/json", R"({"error":"save failed"})"); return;
		}
		auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		const std::string url = "/api/post-file?room=" + std::to_string(room) + "&name=" + encodeUrl(name);
		const std::string author = requesterName(s, root, r.target);
		const bool image = isImageFile(fileName);
		// 图片消息的可见正文故意不包含原始文件名。下载地址仍携带服务器存储名，
		// 可选说明文字和图片则由前端渲染在同一个消息气泡中。
		const std::string text = image ? "发送了图片\n" + (caption.empty() ? std::string{} : caption + "\n") + url
			: "发送了文件：" + name + "\n" + url;
		Message attachment;
		{ std::lock_guard lock(chatMutex); attachment = {nextMessageId++, room, author, text, ip, now, false, replyTo}; messages.push_back(attachment); }
		appendHistory(root, attachment);
		response(s, 201, "Created", "application/json", R"({"ok":true})");
		return;
	}
	if (r.method == "GET" && r.target.starts_with("/api/post-file?")) {
		std::size_t room = 0;
		try { room = std::stoull(queryValue(r.target, "room")); } catch (...) {}
		auto name = safeName(queryValue(r.target, "name"));
		if (!name.empty() && fileResponse(s, root / "chat_files" / std::to_string(room) / utf8Path(name), name)) return;
		response(s, 404, "Not Found", "text/plain", "File not found");
		return;
	}
	constexpr std::string_view up = "/api/upload?name=";
	if (r.method == "POST" && r.target.starts_with(up)) {
		auto name = safeName(decode(r.target.substr(up.size())));
		if (name.empty()) {
			response(s, 400, "Bad Request", "application/json", R"({"error":"文件名无效"})");
			return;
		}
		const fs::path fileName = utf8Path(name);
		if (fileName.empty() || !commitUpload(r, pending / fileName))
			response(s, 500, "Error", "application/json", R"({"error":"保存失败"})");
		else response(s, 202, "Accepted", "application/json", R"({"ok":true,"pending":true})");
		return;
	}
	constexpr std::string_view files = "/files/";
	if (r.method == "GET" && r.target.starts_with(files)) {
		auto encoded = r.target.substr(files.size());
		auto name = safeName(decode(encoded));
		if (!name.empty() && fileResponse(s, uploads / utf8Path(name), encoded)) return;
		response(s, 404, "Not Found", "text/plain", "File not found");
		return;
	}
	response(s, 404, "Not Found", "application/json", R"({"error":"not found"})");
}

// 聊天室类
class ChatRoom {
public:
	unsigned short port() const { return activePort; }

	int start(int x) {
		// 每个已就绪连接最终仍由独立线程处理，避免大文件上传或慢客户端阻塞事件循环。
		auto dispatch = [](SocketHandle accepted, fs::path root) {
			try {
				std::thread([accepted, root = std::move(root)] {
					Socket client(accepted);
					try {
						handle(client.value, root);
					}
					catch (const std::exception& error) {
						std::cerr << "request failed: " << error.what() << '\n';
						response(client.value, 500, "Error", "application/json", R"({"error":"internal server error"})");
					}
					catch (...) {
						std::cerr << "request failed: unknown error\n";
						response(client.value, 500, "Error", "application/json", R"({"error":"internal server error"})");
					}
				}).detach();
			return true;
			}
			catch (const std::exception& error) {
				std::cerr << "worker creation failed: " << error.what() << '\n';
#ifdef _WIN32
				closesocket(accepted);
#else
				close(accepted);
#endif
				return false;
			}
		};

		Winsock w;
		if (!w.ok) return 1;

#ifdef _WIN32
		Socket listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
		if (listener.value == INVALID_HANDLE) return 1;

		sockaddr_in a{};
		a.sin_family = AF_INET;
		inet_pton(AF_INET, "0.0.0.0", &a.sin_addr);
		bool bound = false;
		for (unsigned short candidate = PORT_BEGIN; candidate <= PORT_END; ++candidate) {
			a.sin_port = htons(candidate);
			if (bind(listener.value, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0) {
				activePort = candidate; bound = true; break;
			}
		}
		if (!bound) {
			std::cerr << "bind failed: " << WSAGetLastError() << '\n';
			return 1;
		}
		if (listen(listener.value, SOMAXCONN) != 0) return 1;

		std::cout << "Server started at http://127.0.0.1:" << activePort << "/\n";
		// 调试时如需提示手动停止服务，可在此输出“按 Ctrl+C 停止”。

		const fs::path root = appDir();
		for (;;) {
			if (x == 1)break;
			SocketHandle accepted = accept(listener.value, nullptr, nullptr);
			if (accepted == INVALID_HANDLE) continue;
			DWORD timeout = 10000;
			setsockopt(accepted, SOL_SOCKET, SO_RCVTIMEO,
				reinterpret_cast<const char*>(&timeout), sizeof(timeout));
			setsockopt(accepted, SOL_SOCKET, SO_SNDTIMEO,
				reinterpret_cast<const char*>(&timeout), sizeof(timeout));
			dispatch(accepted, root);
		}
		return 0;
#else
		// Linux 忽略 SIGPIPE，客户端提前断开时 send 返回错误而不是终止整个服务进程。
		std::signal(SIGPIPE, SIG_IGN);
		Socket listener(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
		if (listener.value == INVALID_HANDLE) return 1;
		int reuse = 1;
		setsockopt(listener.value, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = htonl(INADDR_ANY);
		bool bound = false;
		for (unsigned short candidate = PORT_BEGIN; candidate <= PORT_END; ++candidate) {
			address.sin_port = htons(candidate);
			if (bind(listener.value, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) {
				activePort = candidate; bound = true; break;
			}
		}
		if (!bound || listen(listener.value, SOMAXCONN) != 0) {
			std::cerr << "bind/listen failed: " << std::strerror(errno) << '\n';
			return 1;
		}
		const int flags = fcntl(listener.value, F_GETFL, 0);
		if (flags < 0 || fcntl(listener.value, F_SETFL, flags | O_NONBLOCK) < 0) return 1;

		Socket epoll(epoll_create1(EPOLL_CLOEXEC));
		if (epoll.value == INVALID_HANDLE) return 1;
		epoll_event listenerEvent{};
		listenerEvent.events = EPOLLIN;
		listenerEvent.data.fd = listener.value;
		if (epoll_ctl(epoll.value, EPOLL_CTL_ADD, listener.value, &listenerEvent) != 0) return 1;

		std::cout << "Server started at http://127.0.0.1:" << activePort << "/ (epoll)\n";
		const fs::path root = appDir();
		std::array<epoll_event, 1000> events{};
		while (x != 1) {
			const int ready = epoll_wait(epoll.value, events.data(), static_cast<int>(events.size()), -1);
			if (ready < 0) { if (errno == EINTR) continue; return 1; }
			for (int index = 0; index < ready; ++index) {
				const int descriptor = events[static_cast<std::size_t>(index)].data.fd;
				if (descriptor == listener.value) {
					for (;;) {
						const int accepted = accept(listener.value, nullptr, nullptr);
						if (accepted < 0) {
							if (errno == EAGAIN || errno == EWOULDBLOCK) break;
							if (errno == EINTR) continue;
							break;
						}
						fcntl(accepted, F_SETFD, FD_CLOEXEC);
						timeval timeout{10, 0};
						setsockopt(accepted, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
						setsockopt(accepted, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
						epoll_event clientEvent{};
						clientEvent.events = EPOLLIN | EPOLLRDHUP;
						clientEvent.data.fd = accepted;
						if (epoll_ctl(epoll.value, EPOLL_CTL_ADD, accepted, &clientEvent) != 0) close(accepted);
					}
					continue;
				}
				epoll_ctl(epoll.value, EPOLL_CTL_DEL, descriptor, nullptr);
				dispatch(descriptor, root);
			}
		}
#endif
		return 0;
	}
};

} // chitchat 命名空间结束
