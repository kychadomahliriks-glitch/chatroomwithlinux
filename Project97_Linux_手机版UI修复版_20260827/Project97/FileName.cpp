#include "chattingroom.hpp"
#include <atomic>
#include <thread>

int main(int argc, char* argv[]) {
	// --auto 模式供启动脚本和服务器守护进程使用：直接启动服务，不等待控制台输入。
	if (argc > 1 && std::string(argv[1]) == "--auto") {
		// 服务器循环直接运行在主线程：systemd/Docker 发送的终止信号会落到真正的
		// 服务进程上，启动失败的返回码也能原样交给进程管理器处理。
		chitchat::ChatRoom room;
		const int result = room.start(0);
		if (result != 0) std::cerr << "服务启动失败，错误码：" << result << '\n';
		return result;
	}

	// 未指定 --auto 时进入交互模式，方便开发人员在本地手动启动或退出。
	std::cout << "Project97 控制台\n"
		<< "Y - 启动聊天室\n"
		<< "N - 退出程序\n";

	char command{};
	bool started = false;
	std::thread server;
	while (std::cin >> command) {
		// 命令统一转换为大写，因此 y/n 与 Y/N 的行为一致。
		command = static_cast<char>(std::toupper(static_cast<unsigned char>(command)));
		if (command == 'Y') {
			if (started) {
				std::cout << "服务已经运行：http://127.0.0.1:8080/\n";
				continue;
			}
			// started 防止同一进程重复绑定 8080 端口。
			started = true;
			server = std::thread([] {
				chitchat::ChatRoom room;
				const int result = room.start(0);
				if (result != 0) std::cerr << "服务启动失败，错误码：" << result << '\n';
			});
			// 网络服务拥有自己的长期循环，分离线程后主线程继续响应控制台命令。
			server.detach();
			std::cout << "服务已启动：http://127.0.0.1:8080/\n";
		}
		else if (command == 'N') {
			std::cout << "正在退出…\n";
			return 0;
		}
		else {
			std::cout << "请输入 Y 或 N。\n";
		}
	}
	return 0;
}
