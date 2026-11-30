# my_dock_ipc：dock 与各辅助进程（小部件宿主、壁纸宿主）共用的进程间通信层。
#
# 当前内容：共享内存帧缓冲的二进制布局与读写接口声明。模块只有头文件时是 INTERFACE 目标，
# 加入 .cpp 后 mydock_add_module 自动建 STATIC 库，调用点不用改。
#
# 依赖：只允许 QtCore + QtNetwork（QLocalSocket / QLocalServer）；不得出现 QWidget 与业务类型。

mydock_add_module(
    NAME    my_dock_ipc
    SOURCES SharedFrameBuffer.hpp
            SharedFrameLayout.hpp
    DEPS    my_dock_core Qt6::Core Qt6::Gui Qt6::Network
)
