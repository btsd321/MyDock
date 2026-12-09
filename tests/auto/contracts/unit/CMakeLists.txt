# 契约头编译自检：只验证头文件自洽（能单独 include、能实例化值类型），不链接实现。
mydock_add_tests_in_dir(
    LIBS    my_dock_ipc my_dock_wallpaper_client my_dock_wallpaper_common
            my_dock_wallpaper_render_vulkan my_dock_wallpaper_assets my_dock_wallpaper_media_base
            my_dock_wallpaper_format my_dock_wallpaper_source my_dock_wallpaper_media
            my_dock_wallpaper_scene
    LABELS  unit
)
