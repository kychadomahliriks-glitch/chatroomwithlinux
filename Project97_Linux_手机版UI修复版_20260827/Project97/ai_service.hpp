#pragma once

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#endif
#include <algorithm>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#pragma comment(lib, "Winhttp.lib")
#endif

namespace chitchat::ai {

// AI 调用的统一返回结构。业务层只依赖此结构，不直接感知 WinHTTP 细节。
struct Result {
	bool ok{};
	int status{};
	std::string content;
	std::string error;
};

// 管理后台保存的四项核心配置；provider 只影响少量兼容参数，
// baseUrl、model 和 apiKey 均可由管理员独立设置。
struct Config {
	std::string provider{"deepseek"};
	std::string baseUrl{"https://api.deepseek.com"};
	std::string model{"deepseek-v4-flash"};
	std::string apiKey{"sk-e8a57cf73b36431896a7d4fa8bd6895b"};
};

// WinHTTP 使用 UTF-16，而网站内部统一使用 UTF-8，以下两个函数负责边界转换。
#ifdef _WIN32
inline std::string wideToUtf8(std::wstring_view wide) {
	if (wide.empty()) return {};
	const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
	if (size <= 0) return {};
	std::string text(static_cast<std::size_t>(size), '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), text.data(), size, nullptr, nullptr);
	return text;
}

inline std::wstring utf8ToWide(std::string_view text) {
	if (text.empty()) return {};
	const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
	if (size <= 0) return {};
	std::wstring wide(static_cast<std::size_t>(size), L'\0');
	MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), wide.data(), size);
	return wide;
}
#endif

// 读取环境变量作为配置文件的后备来源，便于无管理后台的命令行部署。
inline std::string environment(const wchar_t* name, std::string fallback = {}) {
#ifdef _WIN32
	const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
	if (size == 0) return fallback;
	std::wstring value(size, L'\0');
	const DWORD written = GetEnvironmentVariableW(name, value.data(), size);
	if (written == 0) return fallback;
	value.resize(written);
	return wideToUtf8(value);
#else
	// 环境变量名均为 ASCII；Linux 下把宽字符名收窄后交给 getenv。
	std::string narrow;
	while (*name) narrow += static_cast<char>(*name++);
	const char* value = std::getenv(narrow.c_str());
	return value && *value ? std::string(value) : fallback;
#endif
}

// 构造请求 JSON 前必须转义控制字符，避免用户聊天内容破坏 JSON 结构。
inline std::string jsonEscape(std::string_view text) {
	static constexpr char hex[] = "0123456789ABCDEF";
	std::string out;
	out.reserve(text.size() + 32);
	for (const unsigned char c : text) {
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
			else out += static_cast<char>(c);
		}
	}
	return out;
}

// 把 JSON 中的 Unicode 码点编码为 UTF-8；同时覆盖中文和四字节 Emoji。
inline bool appendUtf8Codepoint(std::string& out, unsigned codepoint) {
	if (codepoint <= 0x7F) out += static_cast<char>(codepoint);
	else if (codepoint <= 0x7FF) {
		out += static_cast<char>(0xC0 | (codepoint >> 6));
		out += static_cast<char>(0x80 | (codepoint & 0x3F));
	}
	else if (codepoint <= 0xFFFF) {
		out += static_cast<char>(0xE0 | (codepoint >> 12));
		out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (codepoint & 0x3F));
	}
	else if (codepoint <= 0x10FFFF) {
		out += static_cast<char>(0xF0 | (codepoint >> 18));
		out += static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F));
		out += static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (codepoint & 0x3F));
	}
	else return false;
	return true;
}

inline int hexValue(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

// 解析 JSON 字符串值。这里只实现当前接口所需的字符串转义，
// 避免为了读取一个 content 字段引入体积较大的第三方 JSON 库。
inline bool parseJsonString(std::string_view json, std::size_t quote, std::string& value) {
	if (quote >= json.size() || json[quote] != '"') return false;
	value.clear();
	for (std::size_t i = quote + 1; i < json.size(); ++i) {
		const char c = json[i];
		if (c == '"') return true;
		if (c != '\\') { value += c; continue; }
		if (++i >= json.size()) return false;
		switch (json[i]) {
		case '"': value += '"'; break; case '\\': value += '\\'; break; case '/': value += '/'; break;
		case 'b': value += '\b'; break; case 'f': value += '\f'; break; case 'n': value += '\n'; break;
		case 'r': value += '\r'; break; case 't': value += '\t'; break;
		case 'u': {
			if (i + 4 >= json.size()) return false;
			unsigned codepoint = 0;
			for (int n = 0; n < 4; ++n) { const int h = hexValue(json[++i]); if (h < 0) return false; codepoint = codepoint * 16 + h; }
			if (codepoint >= 0xD800 && codepoint <= 0xDBFF && i + 6 < json.size() && json[i + 1] == '\\' && json[i + 2] == 'u') {
				unsigned low = 0; std::size_t cursor = i + 2;
				for (int n = 0; n < 4; ++n) { const int h = hexValue(json[++cursor]); if (h < 0) return false; low = low * 16 + h; }
				if (low >= 0xDC00 && low <= 0xDFFF) { codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00); i = cursor; }
			}
			if (!appendUtf8Codepoint(value, codepoint)) return false;
			break;
		}
		default: return false;
		}
	}
	return false;
}

// 从 OpenAI 兼容响应的 choices[0].message.content 中提取总结正文。
inline bool responseContent(std::string_view json, std::string& content) {
	const auto choices = json.find("\"choices\"");
	const auto message = choices == json.npos ? json.npos : json.find("\"message\"", choices);
	const auto key = message == json.npos ? json.npos : json.find("\"content\"", message);
	if (key == json.npos) return false;
	const auto colon = json.find(':', key + 9);
	const auto quote = colon == json.npos ? json.npos : json.find('"', colon + 1);
	return quote != json.npos && parseJsonString(json, quote, content);
}

struct HttpResult {
	bool ok{};
	long status{};
	std::string body;
};

#ifndef _WIN32
// libcurl 通过 C 风格回调分段返回响应体。单独定义函数可以兼容不同发行版中
// curl_easy_setopt 的宏实现，并在这里统一限制响应大小，避免异常接口耗尽内存。
inline std::size_t appendCurlResponse(char* data, std::size_t size, std::size_t count, void* user) {
	const std::size_t bytes = size * count;
	auto& output = *static_cast<std::string*>(user);
	if (output.size() + bytes > 4U * 1024U * 1024U) return 0;
	output.append(data, bytes);
	return bytes;
}
#endif

// 对上层屏蔽 WinHTTP 与 libcurl 差异，统一完成带 Bearer 认证的 JSON POST。
inline HttpResult postJson(std::string_view endpoint, std::string_view apiKey, std::string_view body) {
#ifdef _WIN32
	const std::wstring url = utf8ToWide(endpoint);
	URL_COMPONENTS parts{}; parts.dwStructSize = sizeof(parts);
	parts.dwSchemeLength = static_cast<DWORD>(-1); parts.dwHostNameLength = static_cast<DWORD>(-1);
	parts.dwUrlPathLength = static_cast<DWORD>(-1); parts.dwExtraInfoLength = static_cast<DWORD>(-1);
	if (url.empty() || !WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &parts)) return {};
	const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
	std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
	if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
	const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
	HINTERNET session = WinHttpOpen(L"Project97-AI/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
	if (!session) return {};
	WinHttpSetTimeouts(session, 10000, 10000, 30000, 120000);
	HINTERNET connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
	HINTERNET request = connection ? WinHttpOpenRequest(connection, L"POST", path.c_str(), nullptr,
		nullptr, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0) : nullptr;
	if (!request) { if (connection) WinHttpCloseHandle(connection); WinHttpCloseHandle(session); return {}; }
	const std::wstring headers = L"Content-Type: application/json\r\nAuthorization: Bearer " + utf8ToWide(apiKey) + L"\r\n";
	BOOL success = WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(headers.size()),
		const_cast<char*>(body.data()), static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0);
	if (success) success = WinHttpReceiveResponse(request, nullptr);
	DWORD status = 0, statusSize = sizeof(status);
	if (success) WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
		nullptr, &status, &statusSize, nullptr);
	std::string response;
	while (success && response.size() < 4U * 1024U * 1024U) {
		DWORD available = 0;
		if (!WinHttpQueryDataAvailable(request, &available)) { success = FALSE; break; }
		if (available == 0) break;
		std::vector<char> buffer(available); DWORD read = 0;
		if (!WinHttpReadData(request, buffer.data(), available, &read)) { success = FALSE; break; }
		response.append(buffer.data(), read);
	}
	WinHttpCloseHandle(request); WinHttpCloseHandle(connection); WinHttpCloseHandle(session);
	return {success != FALSE, static_cast<long>(status), std::move(response)};
#else
	static const bool curlReady = [] { return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK; }();
	if (!curlReady) return {};
	CURL* curl = curl_easy_init();
	if (!curl) return {};
	std::string response;
	const std::string url(endpoint);
	std::string authorization = "Authorization: Bearer " + std::string(apiKey);
	curl_slist* headers = nullptr;
	headers = curl_slist_append(headers, "Content-Type: application/json");
	headers = curl_slist_append(headers, authorization.c_str());
	curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
	curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 120L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "Project97-AI/1.0");
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, appendCurlResponse);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
	const CURLcode code = curl_easy_perform(curl);
	long status = 0;
	if (code == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);
	return {code == CURLE_OK, status, std::move(response)};
#endif
}

// Provider 抽象让正式 API 和本地测试实现共享同一套业务调用接口。
class Provider {
public:
	virtual ~Provider() = default;
	virtual Result summarize(std::string_view systemPrompt, std::string_view topicContext) = 0;
	virtual std::string name() const = 0;
	virtual std::string model() const = 0;
};

class CompatibleProvider final : public Provider {
	std::string provider_, apiKey_, baseUrl_, model_;
public:
	explicit CompatibleProvider(Config config) : provider_(std::move(config.provider)), apiKey_(std::move(config.apiKey)),
		baseUrl_(std::move(config.baseUrl)), model_(std::move(config.model)) {}
	std::string name() const override { return provider_; }
	std::string model() const override { return model_; }
	Result summarize(std::string_view systemPrompt, std::string_view topicContext) override {
		if (apiKey_.empty()) return {false, 503, {}, "AI API Key 未配置；请在管理后台的 API 配置中填写"};
		// 管理员既可以填写 API 根地址，也可以直接填写 chat/completions 完整地址。
		std::string endpoint = baseUrl_;
		while (!endpoint.empty() && endpoint.back() == '/') endpoint.pop_back();
		if (!endpoint.ends_with("/chat/completions")) endpoint += "/chat/completions";
		// DeepSeek、OpenAI 和其他兼容服务的输出上限参数名称略有差异。
		std::string body = std::string("{\"model\":\"") + jsonEscape(model_) +
			"\",\"messages\":[{\"role\":\"system\",\"content\":\"" + jsonEscape(systemPrompt) +
			"\"},{\"role\":\"user\",\"content\":\"" + jsonEscape(topicContext) +
			"\"}],\"stream\":false";
		if (provider_ == "deepseek") body += ",\"thinking\":{\"type\":\"disabled\"},\"max_tokens\":1400";
		else if (provider_ == "openai") body += ",\"max_completion_tokens\":1400";
		else body += ",\"max_tokens\":1400";
		body += '}';
		const HttpResult http = postJson(endpoint, apiKey_, body);
		if (!http.ok) return {false, 502, {}, "AI 服务网络请求失败"};
		if (http.status < 200 || http.status >= 300) return {false, static_cast<int>(http.status), {}, "AI 服务返回错误（HTTP " + std::to_string(http.status) + "）"};
		std::string content;
		if (!responseContent(http.body, content) || content.empty()) return {false, 502, {}, "无法解析 AI 总结结果"};
		return {true, static_cast<int>(http.status), std::move(content), {}};
	}
};

class MockProvider final : public Provider {
public:
	std::string name() const override { return "mock"; }
	std::string model() const override { return "local-test"; }
	Result summarize(std::string_view, std::string_view context) override {
		// mock 模式不访问网络，用于本地验证总结按钮、存储和展示流程。
		return {true, 200, "## 话题概览\n已读取当前话题的完整上下文。\n\n## 已有信息\n上下文字符数：" +
			std::to_string(context.size()) + "。\n\n## 当前结论\n这是本地测试 Provider 生成的验证总结。\n\n## 未解决问题\n请配置正式 API 后重新生成。\n\n## 后续建议\n继续补充话题信息并手动更新总结。", {}};
	}
};

// 环境变量配置优先服务于自动化部署；管理后台配置由业务层另行加载。
inline Config environmentConfig() {
	return {environment(L"CHAT_AI_PROVIDER", "deepseek"),
		environment(L"CHAT_AI_BASE_URL", "https://api.deepseek.com"),
		environment(L"CHAT_AI_MODEL", "deepseek-v4-flash"),
		environment(L"CHAT_AI_API_KEY", environment(L"DEEPSEEK_API_KEY"))};
}

// 所有非 mock 服务均按 OpenAI Chat Completions 兼容协议发送请求。
inline std::unique_ptr<Provider> createProvider(Config config) {
	std::transform(config.provider.begin(), config.provider.end(), config.provider.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	if (config.provider == "mock") return std::make_unique<MockProvider>();
	return std::make_unique<CompatibleProvider>(std::move(config));
}

inline std::unique_ptr<Provider> createProvider() {
	return createProvider(environmentConfig());
}

} // chitchat::ai 命名空间结束
