# 不依赖任何业务类型的 IPC 用例：重启策略、会话管道名、帧编解码参数、协议通道与子进程连接。
# 进程级监督（真实子进程、崩溃与退避）由 tests/auto/widgets/unit/tst_hostsupervisor 覆盖。

mydock_add_tests_in_dir(
    LIBS   my_dock_ipc
    LABELS unit
)
