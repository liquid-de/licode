// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "imagegeneration.h"

#include "codex/codexhome.h"
#include "codex/codexsession.h"
#include "config.h"
#include "runtimelaunch.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTemporaryDir>
#include <QTimer>

#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <unistd.h>

namespace licode::cli {

namespace {

constexpr int kTimeoutMs = 180000;
constexpr qsizetype kMaxResponseBytes = kMaxPublishedImageBase64 + 1024 * 1024;

QByteArray decodeImage(const QString &encoded)
{
    if (encoded.isEmpty() || encoded.size() > kMaxPublishedImageBase64)
        return {};
    const auto data = QByteArray::fromBase64Encoding(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    return data && (*data).size() <= kMaxPublishedImageBytes ? *data : QByteArray();
}

QByteArray decodeResponse(const QByteArray &body, bool gemini)
{
    const QJsonObject root = QJsonDocument::fromJson(body).object();
    if (!gemini) {
        const auto images = root.value(QStringLiteral("data")).toArray();
        return images.isEmpty() ? QByteArray() : decodeImage(images.first().toObject().value(QStringLiteral("b64_json")).toString());
    }
    const auto candidates = root.value(QStringLiteral("candidates")).toArray();
    for (const auto &candidate : candidates) {
        const auto parts = candidate.toObject().value(QStringLiteral("content")).toObject().value(QStringLiteral("parts")).toArray();
        for (const auto &part : parts) {
            const auto inlineData = part.toObject().value(QStringLiteral("inlineData")).toObject();
            const auto image = decodeImage(inlineData.value(QStringLiteral("data")).toString());
            if (!image.isEmpty())
                return image;
        }
    }
    return {};
}

} // namespace

static QByteArray readImageDescriptor(int fd)
{
    if (fd < 0)
        return {};
    QFile file;
    if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return {};
    }
    struct stat info {};
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size > kMaxPublishedImageBytes)
        return {};
    return file.read(kMaxPublishedImageBytes + 1);
}

QByteArray readImageFile(const QString &path)
{
    if (path.isEmpty() || path.size() > 4096 || path.contains(QChar::Null))
        return {};
    return readImageDescriptor(::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
}

QByteArray readWorkspaceImage(const QString &directory, const QString &path)
{
    if (path.isEmpty() || path.contains(QChar::Null))
        return {};
    const int root = ::open(QFile::encodeName(directory).constData(), O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (root < 0)
        return {};
    const QByteArray relative = QFile::encodeName(QDir(directory).relativeFilePath(path));
    // Check containment during the open as well as when resolving the tool
    // path, in case another process changes a workspace symlink in between.
    const open_how how{.flags = O_RDONLY | O_NONBLOCK | O_CLOEXEC, .mode = 0,
                       .resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS};
    const int fd = static_cast<int>(::syscall(SYS_openat2, root, relative.constData(), &how, sizeof(how)));
    ::close(root);
    return readImageDescriptor(fd);
}

QByteArray codexImageBytes(const QJsonObject &item, const QProcessEnvironment &environment)
{
    const QByteArray inlineImage = decodeImage(item.value(QStringLiteral("result")).toString());
    if (!inlineImage.isEmpty())
        return inlineImage;
    // A native image item can carry a saved path. Accept files only from
    // Codex's own generated image directory, never paths from assistant text.
    const QString home = codexHomeDirectory(environment);
    if (home.isEmpty())
        return {};
    const QString root = QFileInfo(home + QStringLiteral("/generated_images")).canonicalFilePath();
    const QString path = QFileInfo(item.value(QStringLiteral("savedPath")).toString()).canonicalFilePath();
    if (!root.isEmpty() && path.startsWith(root + QLatin1Char('/')))
        return readWorkspaceImage(root, path);
    return {};
}

ImageGeneration::ImageGeneration(QObject *parent) : QObject(parent) {}
ImageGeneration::~ImageGeneration() = default;

QString ImageGeneration::start(const UserConfig &config, const QString &prompt, QString *error)
{
    const QString gptKey = qEnvironmentVariable("OPENAI_API_KEY").trimmed();
    const QString geminiKey = effectiveGeminiApiKey(config);
    if (config.imageProvider == QLatin1String("gemini")) {
        if (!geminiKey.isEmpty()) {
            startApi(QStringLiteral("gemini"), geminiKey, prompt);
            return QStringLiteral("gemini");
        }
        if (!config.imageProviderFallback) {
            *error = QStringLiteral("Set the Gemini API key in Settings → Models to generate images.");
            return {};
        }
    }

    if (!gptKey.isEmpty()) {
        startApi(QStringLiteral("gpt"), gptKey, prompt);
        return QStringLiteral("gpt");
    }
    if (startCodex(prompt, error))
        return QStringLiteral("gpt");
    if (config.imageProviderFallback && config.imageProvider == QLatin1String("gpt") && !geminiKey.isEmpty()) {
        startApi(QStringLiteral("gemini"), geminiKey, prompt);
        return QStringLiteral("gemini");
    }
    *error = QStringLiteral("GPT Image requires Codex with image generation or OPENAI_API_KEY. %1").arg(*error);
    return {};
}

bool ImageGeneration::startCodex(const QString &prompt, QString *error)
{
    m_scratch = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/licode-image-worker-XXXXXX"));
    if (!m_scratch->isValid()) {
        *error = QStringLiteral("Could not create a temporary folder.");
        return false;
    }
    const RuntimeLaunch launch = prepareLaunch(Runtime::Codex, m_scratch->path(), PermissionMode::Manual, false);
    if (!launch.ok()) {
        *error = launch.message;
        return false;
    }

    CodexRunOptions options;
    options.executable = launch.executable;
    options.workingDirectory = launch.project.launchDir;
    options.untrustedRoots = launch.codexUntrustedRoots;
    options.environment = launch.environment.environment;
    options.headless = true;
    options.imageWorker = true;
    options.systemPrompt = QStringLiteral("Use the native image generation tool exactly once to fulfill the requested image. "
                                          "Only use that tool. Do not execute commands, inspect files, or create a substitute. "
                                          "If the tool is unavailable, state that briefly.");
    auto *session = new CodexSession(options, this);
    connect(session, &AgentSession::ready, this, [session, prompt] { session->sendPrompt(prompt); });
    connect(session, &CodexSession::imageGenerated, this, [this, environment = options.environment](const QJsonObject &item) {
        const QByteArray bytes = codexImageBytes(item, environment);
        if (!bytes.isEmpty())
            complete(bytes, {});
    });
    connect(session, &AgentSession::turnFinished, this, [this] {
        complete({}, QStringLiteral("Codex did not return an image. Check native image generation or set OPENAI_API_KEY."));
    });
    connect(session, &AgentSession::ended, this, [this] {
        complete({}, QStringLiteral("The Codex image session ended. Check your Codex login or set OPENAI_API_KEY."));
    });
    QTimer::singleShot(kTimeoutMs, this, [this] { complete({}, QStringLiteral("Codex image generation timed out.")); });
    QTimer::singleShot(0, session, &AgentSession::start);
    return true;
}

void ImageGeneration::startApi(const QString &provider, const QString &key, const QString &prompt)
{
    const bool gemini = provider == QLatin1String("gemini");
    // Use fixed native provider endpoints. The chat-compatible Gemini base
    // URL can point elsewhere and must never receive this image request.
    const QUrl endpoint(gemini
        ? QStringLiteral("https://generativelanguage.googleapis.com/v1beta/models/gemini-3.1-flash-image:generateContent")
        : QStringLiteral("https://api.openai.com/v1/images/generations"));
    QNetworkRequest request(endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader(gemini ? "x-goog-api-key" : "Authorization", gemini ? key.toUtf8() : ("Bearer " + key.toUtf8()));
    QJsonObject body;
    if (gemini) {
        const QJsonObject content{{QStringLiteral("parts"), QJsonArray{QJsonObject{{QStringLiteral("text"), prompt}}}}};
        body = {{QStringLiteral("contents"), QJsonArray{content}},
                {QStringLiteral("generationConfig"), QJsonObject{{QStringLiteral("responseModalities"), QJsonArray{QStringLiteral("IMAGE")}}}}};
    } else {
        body = {{QStringLiteral("model"), QStringLiteral("gpt-image-2.6-flare")},
                {QStringLiteral("prompt"), prompt}, {QStringLiteral("n"), 1}};
    }

    auto *network = new QNetworkAccessManager(this);
    auto *reply = network->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    reply->setReadBufferSize(kMaxResponseBytes + 1);
    auto buffer = std::make_shared<QByteArray>();
    connect(reply, &QNetworkReply::readyRead, this, [this, reply, buffer] {
        buffer->append(reply->read(kMaxResponseBytes + 1 - buffer->size()));
        if (buffer->size() > kMaxResponseBytes) {
            complete({}, QStringLiteral("The image provider response exceeded the size limit."));
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, buffer, gemini] {
        if (m_finished)
            return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString providerName = gemini ? QStringLiteral("Gemini") : QStringLiteral("GPT Image");
        if (status < 200 || status >= 300 || reply->error() != QNetworkReply::NoError) {
            complete({}, status > 0 ? QStringLiteral("%1 image request failed (HTTP %2).").arg(providerName).arg(status)
                                    : QStringLiteral("Could not reach %1.").arg(providerName));
            return;
        }
        buffer->append(reply->read(kMaxResponseBytes + 1 - buffer->size()));
        const QByteArray bytes = buffer->size() <= kMaxResponseBytes ? decodeResponse(*buffer, gemini) : QByteArray();
        complete(bytes, bytes.isEmpty() ? QStringLiteral("%1 returned no usable image.").arg(providerName) : QString());
    });
    QTimer::singleShot(kTimeoutMs, this, [this] { complete({}, QStringLiteral("The image provider timed out.")); });
}

void ImageGeneration::complete(const QByteArray &bytes, const QString &error)
{
    if (m_finished)
        return;
    m_finished = true;
    emit finished(bytes, error);
}

} // namespace licode::cli
