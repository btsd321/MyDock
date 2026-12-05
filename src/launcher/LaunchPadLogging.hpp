/**
 * @file   LaunchPadLogging.hpp
 * @brief  启动台模块共用的日志分类声明。
 *
 * @note 分类对象在 `LaunchPadModel.cpp` 里定义（`Q_LOGGING_CATEGORY`），
 *       拆出的实现文件 `Q_DECLARE_LOGGING_CATEGORY` 后共用同一个分类。
 */
#pragma once

#include <QLoggingCategory>

Q_DECLARE_LOGGING_CATEGORY(lcLauncher)
