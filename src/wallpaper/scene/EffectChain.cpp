/**
 * @file   EffectChain.cpp
 * @brief  EffectChain 实现：effect / 材质 / 着色器的读取，纹理槽来源与 combo 的推导，uniform 初值。
 *
 * @details
 * - 资源路径先按原样读，读不到再加 effect 所在目录前缀（WE 内置 effect 自带 materials / shaders）；
 * - `#include` 的名字按 `shaders/<名字>` 查找，同样带目录前缀回退；
 * - 场景对象的 pass 覆盖优先取 `passesList`（数组原文），为空时取按下标作键的 `passes`；
 *   `textures` 里的 `null` 表示该槽不覆盖。
 */
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <cmath>

#include "wallpaper/common/shader/ShaderSource.hpp"
#include "wallpaper/format/MaterialDocument.hpp"
#include "wallpaper/scene/EffectChain.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
/// 名字为 `previous` 的绑定指本 effect 的输入。
const QString kPreviousName = QStringLiteral("previous");

/// 渲染目标纹理名的前缀。
const QString kRenderTargetPrefix = QStringLiteral("_rt_");

/**
 * @brief 写入失败原因。
 * @param error 输出位置，可为 nullptr。
 * @param message 原因。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 取 effect json 所在目录。
 * @param file effect json 路径（如 `effects/shake/effect.json`）。
 * @return 带结尾斜杠的目录（如 `effects/shake/`）；没有目录时为空。
 */
QString effectDirectory(const QString& file)
{
    const qsizetype slash = file.lastIndexOf(QLatin1Char('/'));
    return slash < 0 ? QString() : file.left(slash + 1);
}

/**
 * @brief 生成资源的候选路径。
 * @param path 引用的相对路径。
 * @param directory effect 所在目录。
 * @return 原路径在前，带目录前缀的路径在后；目录为空或路径已带前缀时只有原路径。
 */
QStringList candidatePaths(const QString& path, const QString& directory)
{
    QStringList paths{path};
    if (!directory.isEmpty() && !path.startsWith(directory))
    {
        paths.append(directory + path);
    }
    return paths;
}

/**
 * @brief 按候选顺序读第一个存在的资源。
 * @param reader 读资源回调。
 * @param paths 候选路径。
 * @return 内容；都不存在返回 nullopt。
 */
std::optional<QByteArray> readFirst(const AssetReader& reader, const QStringList& paths)
{
    for (const QString& path : paths)
    {
        if (std::optional<QByteArray> bytes = reader(path))
        {
            return bytes;
        }
    }
    return std::nullopt;
}

/**
 * @brief 取场景对象对某个 pass 的覆盖参数。
 * @param effect 场景里的 effect。
 * @param index pass 下标。
 * @return 覆盖对象；没有时为空对象。
 */
QJsonObject scenePassOverride(const format::SceneEffect& effect, qsizetype index)
{
    if (!effect.passesList.isEmpty())
    {
        return index < effect.passesList.size() ? effect.passesList.at(index).toObject()
                                                : QJsonObject();
    }
    return effect.passes.value(QString::number(index)).toObject();
}

/**
 * @brief 解析覆盖参数里的纹理槽列表。
 * @param value `textures` 字段。
 * @return 槽列表；非字符串元素（含 null）记空串，表示该槽不覆盖。
 */
QStringList overrideTextures(const QJsonValue& value)
{
    QStringList textures;
    const QJsonArray array = value.toArray();
    for (qsizetype index = 0; index < array.size() && index < rhi::kMaxTextureSlots; ++index)
    {
        textures.append(array.at(index).isString() ? array.at(index).toString().trimmed()
                                                   : QString());
    }
    return textures;
}

/**
 * @brief 解析覆盖参数里的 combo。
 * @param value `combos` 字段。
 * @return combo 名 → 取值；无法转成数字的跳过。
 */
QHash<QString, qint32> overrideCombos(const QJsonValue& value)
{
    QHash<QString, qint32> combos;
    const QJsonObject object = value.toObject();
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
    {
        const QList<qreal> number = parseShaderValue(it.value());
        if (!number.isEmpty())
        {
            combos.insert(
                it.key(),
                static_cast<qint32>(std::round(qBound(-2147483647.0, number.at(0), 2147483647.0))));
        }
    }
    return combos;
}

/**
 * @brief 取槽号对应的纹理名。
 * @param textures 槽列表。
 * @param slot 槽号。
 * @return 名字；越界或空串返回空。
 */
QString textureAt(const QStringList& textures, qint32 slot)
{
    return slot < textures.size() ? textures.at(slot).trimmed() : QString();
}

/**
 * @brief 把一个纹理名解析成槽来源。
 * @param name 纹理名（`previous`、`_rt_xxx` 或纹理资源名）。
 * @param fbos 本 effect 声明的 FBO 名。
 * @param directory effect 所在目录。
 * @param input 输出来源。
 * @param error 失败原因，可为 nullptr。
 * @return 成功返回 true；引用未声明的渲染目标或名字无法解析成资源时返回 false。
 */
bool resolveNamedInput(const QString& name, const QSet<QString>& fbos, const QString& directory,
                       EffectInput* input, QString* error)
{
    if (name.compare(kPreviousName, Qt::CaseInsensitive) == 0)
    {
        input->kind = EffectInputKind::Previous;
        return true;
    }
    if (name.startsWith(kRenderTargetPrefix))
    {
        if (!fbos.contains(name))
        {
            setError(error, QStringLiteral("引用了未声明的渲染目标：%1").arg(name));
            return false;
        }
        input->kind = EffectInputKind::Fbo;
        input->fbo = name;
        return true;
    }
    const QString path = texturePathForName(name);
    if (path.isEmpty())
    {
        setError(error, QStringLiteral("纹理名无法解析：%1").arg(name));
        return false;
    }
    input->kind = EffectInputKind::Asset;
    input->assetPaths = candidatePaths(path, directory);
    return true;
}

/**
 * @brief 缓存键：一组候选路径 + 可选阶段后缀。
 * @param paths 候选路径（按读取顺序；同一场景内组合固定）。
 * @param stage 阶段后缀（着色器源码用 `.vert` / `.frag`），可为空。
 * @return 键。
 */
QString resourceKey(const QStringList& paths, const QByteArray& stage = {})
{
    return paths.join(QLatin1Char('|')) + QString::fromLatin1(stage);
}

/**
 * @brief 判断缓存还能否放下这么多原始字节。
 * @param cache 缓存。
 * @param bytes 本次要缓存的原始字节数。
 * @return 放得下返回 true。
 */
bool cacheHasRoom(const WeProgramCache& cache, qsizetype bytes)
{
    return cache.cachedBytes + bytes <= kMaxWeCacheBytes;
}

/**
 * @brief 读并解析 effect.json（按路径缓存解析结果与失败原因）。
 * @param reader 读资源回调。
 * @param file effect json 路径。
 * @param cache 缓存，可为 nullptr。
 * @param error 失败原因，可为 nullptr。
 * @return 解析结果；缺失或无法解析返回 nullopt。
 */
std::optional<format::EffectDocument> loadEffectDocument(const AssetReader& reader,
                                                         const QString& file, WeProgramCache* cache,
                                                         QString* error)
{
    if (cache != nullptr)
    {
        const auto found = cache->effectDocuments.constFind(file);
        if (found != cache->effectDocuments.constEnd())
        {
            return *found;
        }
        const auto failed = cache->effectFailures.constFind(file);
        if (failed != cache->effectFailures.constEnd())
        {
            setError(error, *failed);
            return std::nullopt;
        }
    }
    const std::optional<QByteArray> bytes = reader(file);
    if (!bytes.has_value())
    {
        const QString message = QStringLiteral("effect 缺失：%1").arg(file);
        if (cache != nullptr)
        {
            cache->effectFailures.insert(file, message);
        }
        setError(error, message);
        return std::nullopt;
    }
    QString parseError;
    const std::optional<format::EffectDocument> document =
        format::parseEffectDocument(*bytes, &parseError);
    if (cache != nullptr && cacheHasRoom(*cache, bytes->size()))
    {
        if (document.has_value())
        {
            cache->effectDocuments.insert(file, *document);
        }
        else
        {
            cache->effectFailures.insert(file,
                                         QStringLiteral("effect 无法解析：%1").arg(parseError));
        }
        cache->cachedBytes += bytes->size();
    }
    if (!document.has_value())
    {
        setError(error, QStringLiteral("effect 无法解析：%1").arg(parseError));
        return std::nullopt;
    }
    return document;
}

/**
 * @brief 读并解析一个材质 json（按候选路径缓存解析结果与失败原因）。
 * @param reader 读资源回调。
 * @param paths 候选路径。
 * @param context 失败原因里的上下文（如 `pass 0`）。
 * @param cache 缓存，可为 nullptr。
 * @param error 失败原因，可为 nullptr。
 * @return 解析结果；缺失或无法解析返回 nullopt。
 */
std::optional<format::MaterialDocument> loadMaterialDocument(const AssetReader& reader,
                                                             const QStringList& paths,
                                                             const QString& context,
                                                             WeProgramCache* cache, QString* error)
{
    const QString key = resourceKey(paths);
    if (cache != nullptr)
    {
        const auto found = cache->materialDocuments.constFind(key);
        if (found != cache->materialDocuments.constEnd())
        {
            return *found;
        }
        const auto failed = cache->materialFailures.constFind(key);
        if (failed != cache->materialFailures.constEnd())
        {
            setError(error, *failed);
            return std::nullopt;
        }
    }
    const std::optional<QByteArray> bytes = readFirst(reader, paths);
    if (!bytes.has_value())
    {
        const QString message =
            QStringLiteral("%1 的材质缺失：%2").arg(context, paths.constFirst());
        if (cache != nullptr)
        {
            cache->materialFailures.insert(key, message);
        }
        setError(error, message);
        return std::nullopt;
    }
    QString parseError;
    const std::optional<format::MaterialDocument> document =
        format::parseMaterialDocument(*bytes, &parseError);
    const QString failure = QStringLiteral("%1 的材质无法解析：%2").arg(context, parseError);
    if (cache != nullptr && cacheHasRoom(*cache, bytes->size()))
    {
        if (document.has_value())
        {
            cache->materialDocuments.insert(key, *document);
        }
        else
        {
            cache->materialFailures.insert(key, failure);
        }
        cache->cachedBytes += bytes->size();
    }
    if (!document.has_value())
    {
        setError(error, failure);
        return std::nullopt;
    }
    return document;
}

/**
 * @brief 读一个着色器阶段并展开 `#include`（按候选路径与阶段缓存展开结果）。
 * @param reader 读资源回调。
 * @param paths 候选路径。
 * @param stage 阶段后缀（`.vert` / `.frag`）。
 * @param includes include 解析回调。
 * @param context 失败原因里的上下文（如 `pass 0`）。
 * @param cache 缓存，可为 nullptr。
 * @param error 失败原因，可为 nullptr。
 * @return 展开后的源码；读取失败、展开失败或超过 `kMaxShaderSourceBytes` 时返回 nullopt。
 */
std::optional<QByteArray> loadShaderSource(const AssetReader& reader, const QStringList& paths,
                                           const QByteArray& stage, const IncludeResolver& includes,
                                           const QString& context, WeProgramCache* cache,
                                           QString* error)
{
    const QString key = resourceKey(paths, stage);
    if (cache != nullptr)
    {
        const auto found = cache->shaderSources.constFind(key);
        if (found != cache->shaderSources.constEnd())
        {
            return *found;
        }
        const auto failed = cache->shaderFailures.constFind(key);
        if (failed != cache->shaderFailures.constEnd())
        {
            setError(error, *failed);
            return std::nullopt;
        }
    }
    QString message;
    std::optional<QByteArray> expanded;
    const std::optional<QByteArray> raw = readFirst(reader, paths);
    if (!raw.has_value())
    {
        message = QStringLiteral("%1 的着色器缺失：%2").arg(context, paths.constFirst());
    }
    else if (raw->size() > kMaxShaderSourceBytes)
    {
        message = QStringLiteral("%1 的着色器超过 %2 字节").arg(context).arg(kMaxShaderSourceBytes);
    }
    else
    {
        QString includeError;
        expanded = expandIncludes(*raw, includes, &includeError);
        if (!expanded.has_value())
        {
            message = QStringLiteral("%1：%2").arg(context, includeError);
        }
    }
    if (cache != nullptr)
    {
        if (expanded.has_value() && cacheHasRoom(*cache, expanded->size()))
        {
            cache->shaderSources.insert(key, *expanded);
            cache->cachedBytes += expanded->size();
        }
        else if (!expanded.has_value())
        {
            cache->shaderFailures.insert(key, message);
        }
    }
    if (!expanded.has_value())
    {
        setError(error, message);
    }
    return expanded;
}

/**
 * @brief 读取并改写一个 pass 的着色器（带缓存）。
 * @param shader 着色器名（如 `effects/shake`）。
 * @param vertex 顶点源码（已展开 include）。
 * @param fragment 片元源码（已展开 include）。
 * @param combos 最终 combo 取值。
 * @param cache 缓存，可为 nullptr。
 * @param error 失败原因，可为 nullptr。
 * @return 改写结果；失败返回 nullopt。
 */
std::optional<WeProgram> translateCached(const QString& shader, const QByteArray& vertex,
                                         const QByteArray& fragment,
                                         const QHash<QString, qint32>& combos,
                                         WeProgramCache* cache, QString* error)
{
    const QString key = programCacheKey(shader, combos);
    if (cache != nullptr)
    {
        const auto found = cache->programs.constFind(key);
        if (found != cache->programs.constEnd())
        {
            return *found;
        }
        const auto failed = cache->failures.constFind(key);
        if (failed != cache->failures.constEnd())
        {
            setError(error, *failed);
            return std::nullopt;
        }
    }
    QString translateError;
    std::optional<WeProgram> program =
        translateWeShader(shader, vertex, fragment, combos, &translateError);
    if (cache != nullptr)
    {
        if (program.has_value())
        {
            cache->programs.insert(key, *program);
        }
        else
        {
            cache->failures.insert(key, translateError);
        }
    }
    if (!program.has_value())
    {
        setError(error, translateError);
    }
    return program;
}

/**
 * @brief 写 uniform 初值：注解默认值 → 材质常量 → 场景常量。
 * @param program 改写结果。
 * @param materialConstants 材质的 `constantshadervalues`。
 * @param sceneConstants 场景对象 pass 的 `constantshadervalues`。
 * @return uniform 块。
 */
QByteArray baseUniformBlock(const WeProgram& program,
                            const QHash<QString, QJsonValue>& materialConstants,
                            const QJsonObject& sceneConstants)
{
    QByteArray block(program.program.uniformBlockBytes, '\0');
    for (const WeUniform& uniform : program.uniforms)
    {
        writeWeUniform(uniform, uniform.defaults, &block);
        for (const QString& key : {uniform.materialKey, uniform.name})
        {
            if (!key.isEmpty() && materialConstants.contains(key))
            {
                writeWeUniform(uniform, parseShaderValue(materialConstants.value(key)), &block);
                break;
            }
        }
        for (const QString& key : {uniform.materialKey, uniform.name})
        {
            if (!key.isEmpty() && sceneConstants.contains(key))
            {
                writeWeUniform(uniform, parseShaderValue(sceneConstants.value(key)), &block);
                break;
            }
        }
    }
    return block;
}
}  // namespace

std::optional<EffectPlan> planEffect(const format::SceneEffect& effect, const AssetReader& reader,
                                     WeProgramCache* cache, QString* error)
{
    if (!reader)
    {
        setError(error, QStringLiteral("没有资源读取回调"));
        return std::nullopt;
    }
    const QString directory = effectDirectory(effect.file);
    const std::optional<format::EffectDocument> document =
        loadEffectDocument(reader, effect.file, cache, error);
    if (!document.has_value())
    {
        return std::nullopt;
    }
    if (document->passMaterials.isEmpty() ||
        document->passMaterials.size() != document->passOverrides.size())
    {
        setError(error, QStringLiteral("effect 没有 pass"));
        return std::nullopt;
    }
    if (document->passMaterials.size() > kMaxEffectPasses)
    {
        setError(error, QStringLiteral("effect 的 pass 超过 %1 个").arg(kMaxEffectPasses));
        return std::nullopt;
    }
    if (document->fbos.size() > kMaxEffectFbos)
    {
        setError(error, QStringLiteral("effect 的 FBO 超过 %1 个").arg(kMaxEffectFbos));
        return std::nullopt;
    }

    EffectPlan plan;
    plan.id = effect.id;
    plan.file = effect.file;
    QSet<QString> fboNames;
    for (const format::EffectFbo& fbo : document->fbos)
    {
        if (fbo.scale < 1 || fbo.scale > kMaxEffectFboScale)
        {
            setError(error,
                     QStringLiteral("FBO %1 的缩小倍数非法：%2").arg(fbo.name).arg(fbo.scale));
            return std::nullopt;
        }
        if (!fbo.name.startsWith(kRenderTargetPrefix) || fboNames.contains(fbo.name))
        {
            setError(error, QStringLiteral("FBO 名非法或重复：%1").arg(fbo.name));
            return std::nullopt;
        }
        fboNames.insert(fbo.name);
        plan.fbos.append({fbo.name, fbo.scale});
    }

    const IncludeResolver includes = [&reader, &directory](const QString& name)
    {
        return readFirst(reader, candidatePaths(QStringLiteral("shaders/") + name, directory));
    };

    // 上一个 pass 的输出目标：槽 0 默认取「链上最近输出」，若与本 pass 的目标相同就是反馈回路
    QString previousTarget;
    for (qsizetype index = 0; index < document->passMaterials.size(); ++index)
    {
        const QString passName = QStringLiteral("pass %1").arg(index);
        const QString materialPath = document->passMaterials.at(index);
        const format::MaterialPass& passOverride = document->passOverrides.at(index);
        if (materialPath.isEmpty())
        {
            setError(error, QStringLiteral("%1 不是材质 pass（不支持 command）").arg(passName));
            return std::nullopt;
        }
        const std::optional<format::MaterialDocument> material = loadMaterialDocument(
            reader, candidatePaths(materialPath, directory), passName, cache, error);
        if (!material.has_value())
        {
            return std::nullopt;
        }
        const format::MaterialPass& materialPass = material->passes.constFirst();
        if (materialPass.shader.isEmpty())
        {
            setError(error, QStringLiteral("%1 的材质没有 shader").arg(passName));
            return std::nullopt;
        }

        // 读源码并展开 include（按候选路径与阶段缓存展开结果）
        std::array<QByteArray, 2> sources{};
        const std::array<const char*, 2> extensions{".vert", ".frag"};
        for (size_t stage = 0; stage < sources.size(); ++stage)
        {
            const QString path =
                QStringLiteral("shaders/") + materialPass.shader + QLatin1String(extensions[stage]);
            const std::optional<QByteArray> expanded =
                loadShaderSource(reader, candidatePaths(path, directory),
                                 QByteArray(extensions[stage]), includes, passName, cache, error);
            if (!expanded.has_value())
            {
                return std::nullopt;
            }
            sources[stage] = *expanded;
        }

        const QJsonObject sceneOverride = scenePassOverride(effect, index);
        const QStringList sceneTextures =
            overrideTextures(sceneOverride.value(QStringLiteral("textures")));
        const QHash<QString, qint32> sceneCombos =
            overrideCombos(sceneOverride.value(QStringLiteral("combos")));
        const QJsonObject sceneConstants =
            sceneOverride.value(QStringLiteral("constantshadervalues")).toObject();

        // 每个槽显式给出的纹理名：bind → 场景覆盖 → 材质
        std::array<QString, rhi::kMaxTextureSlots> explicitNames{};
        for (qint32 slot = 0; slot < rhi::kMaxTextureSlots; ++slot)
        {
            if (passOverride.binds.contains(slot))
            {
                explicitNames[static_cast<size_t>(slot)] = passOverride.binds.value(slot).trimmed();
            }
            else if (!textureAt(sceneTextures, slot).isEmpty())
            {
                explicitNames[static_cast<size_t>(slot)] = textureAt(sceneTextures, slot);
            }
            else
            {
                explicitNames[static_cast<size_t>(slot)] = textureAt(materialPass.textures, slot);
            }
        }
        for (auto it = passOverride.binds.constBegin(); it != passOverride.binds.constEnd(); ++it)
        {
            if (it.key() >= rhi::kMaxTextureSlots)
            {
                setError(error,
                         QStringLiteral("%1 绑定的纹理槽越界：%2").arg(passName).arg(it.key()));
                return std::nullopt;
            }
        }

        // combo：着色器默认值 → 材质 → 场景；采样器注解的 combo 跟随该槽是否显式绑定
        const WeShaderAnnotations annotations = scanShaderAnnotations(sources[0], sources[1]);
        QHash<QString, qint32> combos = annotations.comboDefaults;
        QSet<QString> givenCombos;
        for (const QHash<QString, qint32>* layer : {&materialPass.combos, &sceneCombos})
        {
            for (auto it = layer->constBegin(); it != layer->constEnd(); ++it)
            {
                combos.insert(it.key(), it.value());
                givenCombos.insert(it.key());
            }
        }
        for (auto it = annotations.samplers.constBegin(); it != annotations.samplers.constEnd();
             ++it)
        {
            const QString& combo = it->combo;
            if (combo.isEmpty() || it.key() < 0 || it.key() >= rhi::kMaxTextureSlots)
            {
                continue;
            }
            if (!explicitNames[static_cast<size_t>(it.key())].isEmpty())
            {
                combos.insert(combo, 1);
            }
            else if (!givenCombos.contains(combo))
            {
                combos.insert(combo, 0);
            }
        }

        QString translateError;
        // 缓存键带上 effect 目录：同名着色器在不同 effect 目录下可能是不同源码
        const std::optional<WeProgram> program =
            translateCached(directory + materialPass.shader, sources[0], sources[1], combos, cache,
                            &translateError);
        if (!program.has_value())
        {
            setError(error, QStringLiteral("%1：%2").arg(passName, translateError));
            return std::nullopt;
        }

        EffectPassPlan passPlan;
        passPlan.program = *program;
        passPlan.target = passOverride.target.trimmed();
        if (!passPlan.target.isEmpty() && !fboNames.contains(passPlan.target))
        {
            setError(error,
                     QStringLiteral("%1 的输出目标未声明：%2").arg(passName, passPlan.target));
            return std::nullopt;
        }
        for (qint32 slot = 0; slot < program->program.textureSlotCount; ++slot)
        {
            EffectInput& input = passPlan.inputs[static_cast<size_t>(slot)];
            const QString& name = explicitNames[static_cast<size_t>(slot)];
            if (!name.isEmpty())
            {
                QString inputError;
                if (!resolveNamedInput(name, fboNames, directory, &input, &inputError))
                {
                    setError(
                        error,
                        QStringLiteral("%1 纹理槽 %2：%3").arg(passName).arg(slot).arg(inputError));
                    return std::nullopt;
                }
            }
            else if (slot == 0)
            {
                input.kind = EffectInputKind::Current;
            }
            else if (annotations.samplers.contains(slot) &&
                     !annotations.samplers.value(slot).defaultTexture.isEmpty())
            {
                const QString path =
                    texturePathForName(annotations.samplers.value(slot).defaultTexture);
                if (!path.isEmpty())
                {
                    input.kind = EffectInputKind::Asset;
                    input.assetPaths = candidatePaths(path, directory);
                }
            }
            if (input.kind == EffectInputKind::Fbo && input.fbo == passPlan.target)
            {
                setError(
                    error,
                    QStringLiteral("%1 读写同一个渲染目标：%2").arg(passName, passPlan.target));
                return std::nullopt;
            }
        }
        // 槽 0 的 Current 指向链上最近输出：上一个 pass 写过同一个 FBO 时，本 pass 会在
        // 采样自己正在写的目标（反馈回路，Vulkan 会报错或按未定义行为处理）
        if (!passPlan.target.isEmpty() && passPlan.target == previousTarget &&
            passPlan.inputs[0].kind == EffectInputKind::Current)
        {
            setError(error,
                     QStringLiteral("%1 读写同一个渲染目标：%2").arg(passName, passPlan.target));
            return std::nullopt;
        }
        passPlan.baseUniforms = baseUniformBlock(*program, materialPass.constants, sceneConstants);
        plan.usesTime = plan.usesTime || program->usesTime;
        plan.passes.append(passPlan);
        previousTarget = passPlan.target;
    }
    return plan;
}
}  // namespace my_dock::wallpaper::scene
