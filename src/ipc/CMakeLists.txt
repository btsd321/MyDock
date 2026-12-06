# my_dock_ipc：dock 与各辅助进程（小部件宿主、壁纸宿主）共用的进程间通信层。
#
# 内容：消息结构与通用错误码、帧编解码、会话管道名、退避重启策略、父进程侧协议通道与
# 进程监督、子进程侧连接，以及共享内存帧缓冲的二进制布局与读写接口声明。契约见 docs/ipc.md。
#
# 依赖：只允许 QtCore + QtNetwork（QLocalSocket / QLocalServer）；不得出现 QWidget 与业务类型。
# Qt6::Gui 只因 SharedFrameBuffer.hpp 的接口用到 QImage。

mydock_add_module(
    NAME    my_dock_ipc
    SOURCES ChildConnection.cpp
            ChildConnection.hpp
            FrameBufferPool.cpp
            FrameBufferPool.hpp
            FrameCodec.cpp
            FrameCodec.hpp
            IpcMessage.hpp
            ProcessSupervisor.cpp
            ProcessSupervisor.hpp
            ProtocolChannel.cpp
            ProtocolChannel.hpp
            RestartPolicy.hpp
            SessionPipeName.cpp
            SessionPipeName.hpp
            SharedFrameBuffer.cpp
            SharedFrameBuffer.hpp
            SharedFrameLayout.hpp
    DEPS    my_dock_core Qt6::Core Qt6::Gui Qt6::Network
    # SharedFrameBuffer.cpp：OpenProcessToken / ConvertSidToStringSidW / SDDL 转换
    PRIVATE_DEPS Advapi32 Boost::pool
)
