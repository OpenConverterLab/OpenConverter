/*
 * Copyright 2025 Jack Lau
 * Email: jacklau1222gm@gmail.com
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "../include/base_page.h"
#include "../include/open_converter.h"
#include "../include/shared_data.h"
#include <QLineEdit>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace {

bool IsStillImageCodec(AVCodecID id) {
    switch (id) {
    case AV_CODEC_ID_MJPEG:
    case AV_CODEC_ID_MJPEGB:
    case AV_CODEC_ID_PNG:
    case AV_CODEC_ID_BMP:
    case AV_CODEC_ID_TIFF:
    case AV_CODEC_ID_WEBP:
    case AV_CODEC_ID_GIF:
    case AV_CODEC_ID_JPEG2000:
    case AV_CODEC_ID_LJPEG:
    case AV_CODEC_ID_JPEGLS:
    case AV_CODEC_ID_TARGA:
    case AV_CODEC_ID_PPM:
    case AV_CODEC_ID_PAM:
        return true;
    default:
        return false;
    }
}

struct InputKind {
    bool ok;
    bool hasVideo;
    bool hasAudio;
    bool stillImage;
};

InputKind ProbeInputKind(const QString &path) {
    InputKind kind = {false, false, false, false};
    if (path.isEmpty()) {
        return kind;
    }

    AVFormatContext *ctx = nullptr;
    const std::string utf8 = path.toStdString();
    if (avformat_open_input(&ctx, utf8.c_str(), nullptr, nullptr) < 0) {
        return kind;
    }
    if (avformat_find_stream_info(ctx, nullptr) < 0) {
        avformat_close_input(&ctx);
        return kind;
    }

    kind.ok = true;
    AVCodecID videoId = AV_CODEC_ID_NONE;
    int64_t videoFrames = 0;
    for (unsigned int i = 0; i < ctx->nb_streams; ++i) {
        AVStream *stream = ctx->streams[i];
        const AVMediaType type = stream->codecpar->codec_type;
        if (type == AVMEDIA_TYPE_AUDIO) {
            kind.hasAudio = true;
        } else if (type == AVMEDIA_TYPE_VIDEO &&
                   !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC) &&
                   !kind.hasVideo) {
            kind.hasVideo = true;
            videoId = stream->codecpar->codec_id;
            videoFrames = stream->nb_frames;
        }
    }
    if (!kind.hasVideo) {
        for (unsigned int i = 0; i < ctx->nb_streams; ++i) {
            AVStream *stream = ctx->streams[i];
            if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                kind.hasVideo = true;
                videoId = stream->codecpar->codec_id;
                videoFrames = stream->nb_frames;
                break;
            }
        }
    }

    if (kind.hasVideo && IsStillImageCodec(videoId) && !kind.hasAudio) {
        const bool manyFrames = videoFrames > 1;
        const bool longDuration = ctx->duration != AV_NOPTS_VALUE &&
                                  ctx->duration > AV_TIME_BASE / 2;
        kind.stillImage = !manyFrames && !longDuration;
    }

    avformat_close_input(&ctx);
    return kind;
}

bool KindAccepts(SharedFileKind accepted, const InputKind &kind) {
    if (!kind.ok) {
        return false;
    }
    switch (accepted) {
    case SharedFileKind::Any:
        return true;
    case SharedFileKind::StillImage:
        return kind.stillImage;
    case SharedFileKind::HasAudio:
        return kind.hasAudio && !kind.stillImage;
    case SharedFileKind::HasVideo:
        return kind.hasVideo && !kind.stillImage;
    case SharedFileKind::NotStillImage:
        return !kind.stillImage && (kind.hasAudio || kind.hasVideo);
    }
    return false;
}

} // namespace

BasePage::BasePage(QWidget *parent) : QWidget(parent) {}

BasePage::~BasePage() {}

void BasePage::OnPageActivated() {
    // Default implementation - can be overridden by derived classes
}

void BasePage::OnPageDeactivated() {
    // Default implementation - can be overridden by derived classes
}

void BasePage::HandleSharedDataUpdate(QLineEdit *inputFileLineEdit,
                                       QLineEdit *outputFileLineEdit,
                                       const QString &defaultFormat,
                                       SharedFileKind accepted) {
    if (!inputFileLineEdit || !outputFileLineEdit) {
        return;
    }

    // Get shared data from main window
    OpenConverter *mainWindow = qobject_cast<OpenConverter *>(window());
    if (!mainWindow || !mainWindow->GetSharedData()) {
        return;
    }

    SharedData *sharedData = mainWindow->GetSharedData();
    QString sharedPath = sharedData->GetInputFilePath();

    if (sharedPath.isEmpty()) {
        return;
    }

    // Sharing the path is convenient when the next page can use the file.
    // It is not convenient when a picture lands on Extract Audio and the
    // page will happily write a broken audio file from it.
    if (accepted != SharedFileKind::Any &&
        !KindAccepts(accepted, ProbeInputKind(sharedPath))) {
        return;
    }

    // Check if shared path is different from current input
    if (sharedPath != inputFileLineEdit->text()) {
        // Update input field
        inputFileLineEdit->setText(sharedPath);

        // Call hook for derived class to handle input change
        OnInputFileChanged(sharedPath);

        // Reset output path to auto-generate when input changes
        sharedData->ResetOutputPath();

        // Call hook for derived class to update output path
        OnOutputPathUpdate();
    } else {
        // Input path is the same, but update output path in case format changed
        QString format = defaultFormat;
        QString outputPath = sharedData->GenerateOutputPath(format);
        outputFileLineEdit->setText(outputPath);
    }
}

void BasePage::OnInputFileChanged(const QString &newPath) {
    // Default implementation - can be overridden by derived classes
    Q_UNUSED(newPath);
}

void BasePage::OnOutputPathUpdate() {
    // Default implementation - can be overridden by derived classes
}

void BasePage::RetranslateUi() {
    // Default implementation - can be overridden by derived classes
}
