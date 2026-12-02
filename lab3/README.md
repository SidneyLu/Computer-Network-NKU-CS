# 基于 UDP 的可靠传输

用 C++17 和数据报套接字在用户空间实现面向连接的可靠传输。数据只从发送端到接收端，控制段双向交换。两端窗口大小都是 4，确认采用选择确认，差错检测使用因特网校验和。

## 目录结构

```text
lab3/
  Reliable.sln             解决方案
  build.bat                编译 Release x64
  shared/                  协议与套接字，不含界面
    protocol.h / .cpp      段格式、校验和、编解码
    udp_socket.h / .cpp    socket、bind、sendto、recvfrom、select
    sender.h / .cpp        发送端：握手、流水线、选择重传、关闭
    receiver.h / .cpp      接收端：监听、缓存失序段、选择确认
  sender/                  发送端 WinUI 窗口
  receiver/                接收端 WinUI 窗口
  tests/loopback.cpp       环回测试，校验和与丢包后的按序交付
  bin/sender/              发送端和自包含运行库
  bin/receiver/            接收端和自包含运行库
  bin/loopback/            环回测试程序
  figure/                  实验报告用的窗口截图
  lab3.tex / lab3.pdf      实验报告
```

界面工程只负责输入框、按钮和日志。`socket`、`bind`、`sendto`、`recvfrom`、`select` 和 `closesocket` 在 `shared`。分发程序时分别拷贝整个 `bin\sender` 和 `bin\receiver` 目录，不要只拷贝 exe。目录里的 DLL 和 `*.pri` 是 Windows App SDK 自包含运行库。

## 编译

在已安装 Visual Studio 2022（含“使用 C++ 的 Windows 应用程序开发”工作负载）的机器上，于本目录执行：

```bat
build.bat
```

脚本会加载 x64 编译环境，并用 MSBuild 生成 Release。完成后得到：

- `bin\sender\rdt_sender.exe`
- `bin\receiver\rdt_receiver.exe`
- `bin\loopback\rdt_loopback.exe`

目标系统为 64 位 Windows 10（1809 或更新）或 Windows 11。若提示缺少 `VCRUNTIME140.dll`，安装 Microsoft Visual C++ 2015–2022 x64 可再发行组件。

## 运行

先打开接收端，再打开发送端。两个窗口都在本机时，地址填 `127.0.0.1`，端口填同一个值，默认是 `9103`。

1. 在接收端点击「开始等待」。状态行变为“正在等待连接”。
2. 在发送端把「丢包%」设为 `20`，点击「建立连接」。日志里会出现 SYN、SYNACK 和 ACK。
3. 点击「发送」。文本按每段最多 32 字节拆开，序号从 2 起。窗口里最多有 4 个未确认的数据段。
4. 丢包率大于 0 时，序号 4 的数据段第一次发送会被丢掉，用来在窗口里留下一个空洞。接收端用选择确认的左沿和位掩码指出已缓存的后续段，发送端只重传缺失的序号。
5. 点击「关闭连接」。全部数据确认后发送 FIN，收到 FINACK 后两端回到可再次连接的状态。

发送 txt 或图片时，先在发送端点「选择文件」，连上之后点「发送文件」。文件按每段最多 8192 字节发送。接收端如果收到图片，会在窗口里显示；文本则显示在上方。点「保存」把收到的文件写到自己选的路径。输入框里的「发送」仍然只发送框里的文字。

接收端的「丢包%」默认是 0，这样选择确认更容易送达。把它改成和发送端一样的正数，也可以观察确认段本身丢失后的超时重传。丢包率的取值是 0 到 80。

环回测试不打开窗口，直接在 `127.0.0.1:19103` 上走一遍校验和、20% 丢包和关闭：

```bat
bin\loopback\rdt_loopback.exe
```

输出以 `PASS` 结束时，接收字节与发送字节一致，并且发生过重传。
