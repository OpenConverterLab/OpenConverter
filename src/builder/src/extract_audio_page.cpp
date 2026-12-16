/*
 * Copyright 2024 Jack Lau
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

#include "../include/extract_audio_page.h"
#include "../include/open_converter.h"
#include "../include/shared_data.h"
#include "../include/transcoder_helper.h"
#include "../../common/include/encode_parameter.h"
#include "../../common/include/info.h"
#include "../../common/include/process_parameter.h"
#include "../../engine/include/converter.h"
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QMessageBox>
#include <string>

ExtractAudioPage::ExtractAudioPage(QWidget *parent) : BasePage(parent), converterRunner(nullptr) {
    SetupUI();
}

ExtractAudioPage::~ExtractAudioPage() {
}

void ExtractAudioPage::OnPageActivated() {
    BasePage::OnPageActivated();
    HandleSharedDataUpdate(inputFileSelector->GetLineEdit(), outputFileSelector->GetLineEdit(),
                           formatWidget->GetFormat(), SharedFileKind::HasAudio);
}

void ExtractAudioPage::OnOutputPathUpdate() {
    UpdateOutputPath();
}

void ExtractAudioPage::OnPageDeactivated() {
    BasePage::OnPageDeactivated();
}

void ExtractAudioPage::SetupUI() {
    QVBoxLayout *mainLayout = new QVBoxLayout(this);
    mainLayout->setSpacing(15);
    mainLayout->setContentsMargins(20, 20, 20, 20);

    // Input File Selector
    inputFileSelector = new FileSelectorWidget(
        tr("Input File"),
        FileSelectorWidget::InputFile,
        tr("Select a video file..."),
        tr("Video Files (*.mp4 *.avi *.mkv *.mov *.flv *.wmv *.webm);;All Files (*.*)"),
        tr("Select Video File"),
        this
    );
    connect(inputFileSelector, &FileSelectorWidget::FileSelected, this, &ExtractAudioPage::OnInputFileSelected);
    mainLayout->addWidget(inputFileSelector);

    // Settings Section
    settingsGroupBox = new QGroupBox(tr("Audio Settings"), this);
    QGridLayout *settingsLayout = new QGridLayout(settingsGroupBox);
    settingsLayout->setSpacing(10);

    // Output Format
    formatLabel = new QLabel(tr("Output Format:"), this);
    formatWidget = new FormatSelectorWidget(FormatSelectorWidget::Audio, true, this);
    connect(formatWidget, &FormatSelectorWidget::FormatChanged, this, &ExtractAudioPage::OnFormatChanged);
    settingsLayout->addWidget(formatLabel, 0, 0);
    settingsLayout->addWidget(formatWidget, 0, 1);

    // Bitrate
    bitrateLabel = new QLabel(tr("Bitrate:"), this);
    bitrateWidget = new BitrateWidget(BitrateWidget::Audio, this);
    settingsLayout->addWidget(bitrateLabel, 1, 0);
    settingsLayout->addWidget(bitrateWidget, 1, 1);

    mainLayout->addWidget(settingsGroupBox);

    // Progress Section
    progressWidget = new ProgressWidget(this);
    mainLayout->addWidget(progressWidget);

    // Output File Selector (for single file mode)
    outputFileSelector = new FileSelectorWidget(
        tr("Output File"),
        FileSelectorWidget::OutputFile,
        tr("Output file path will be generated automatically..."),
        tr("Audio Files (*.mp3 *.aac *.ac3 *.flac *.wav *.ogg);;All Files (*.*)"),
        tr("Save Audio File"),
        this
    );
    connect(outputFileSelector, &FileSelectorWidget::FileSelected, this, &ExtractAudioPage::OnOutputFileSelected);
    mainLayout->addWidget(outputFileSelector);

    // Batch Output Widget (for batch mode, replaces output file selector)
    batchOutputWidget = new BatchOutputWidget(this);
    batchOutputWidget->setVisible(false);
    mainLayout->addWidget(batchOutputWidget);

    // Extract Button
    extractButton = new QPushButton(tr("Extract Audio / Add to Queue"), this);
    extractButton->setEnabled(false);
    extractButton->setMinimumHeight(40);
    connect(extractButton, &QPushButton::clicked, this, &ExtractAudioPage::OnExtractClicked);
    mainLayout->addWidget(extractButton);

    // Create conversion runner
    converterRunner = new ConverterRunner(
        progressWidget->GetProgressBar(), progressWidget->GetProgressLabel(), extractButton,
        QT_TR_NOOP("Extracting..."), QT_TR_NOOP("Extract Audio / Add to Queue"),
        QT_TR_NOOP("Success"), QT_TR_NOOP("Audio extracted successfully!"),
        QT_TR_NOOP("Error"), QT_TR_NOOP("Failed to extract audio."),
        this
    );
    connect(converterRunner, &ConverterRunner::ConversionFinished, this, &ExtractAudioPage::OnExtractFinished);

    // Create batch mode helper
    batchModeHelper = new BatchModeHelper(
        inputFileSelector, batchOutputWidget, extractButton,
        QT_TR_NOOP("Extract Audio / Add to Queue"), QT_TR_NOOP("Add to Queue"), this
    );
    batchModeHelper->SetSingleOutputWidget(outputFileSelector);  // Hide output selector in batch mode
    batchModeHelper->SetEncodeParameterCreator([this]() {
        return CreateEncodeParameter();
    });

    // Add stretch to push everything to the top
    mainLayout->addStretch();

    setLayout(mainLayout);
}

void ExtractAudioPage::OnInputFileSelected(const QString &filePath) {
    // Update shared input file path
    OpenConverter *mainWindow = qobject_cast<OpenConverter *>(window());
    if (mainWindow && mainWindow->GetSharedData()) {
        mainWindow->GetSharedData()->SetInputFilePath(filePath);
    }
    UpdateOutputPath();
}

void ExtractAudioPage::OnOutputFileSelected(const QString &filePath) {
    // Mark output path as manually set
    OpenConverter *mainWindow = qobject_cast<OpenConverter *>(window());
    if (mainWindow && mainWindow->GetSharedData()) {
        mainWindow->GetSharedData()->SetOutputFilePath(filePath);
    }
}

void ExtractAudioPage::OnFormatChanged(const QString &format) {
    Q_UNUSED(format);
    UpdateOutputPath();
}

EncodeParameter* ExtractAudioPage::CreateEncodeParameter() {
    EncodeParameter *encodeParam = new EncodeParameter();

    // Get settings
    QString format = formatWidget->GetFormat();
    int bitrate = bitrateWidget->GetBitrate();

    // For batch mode, we don't handle "auto" format here
    // It will be handled per-file if needed
    if (format.isEmpty() || format == "auto") {
        // Default use copy mode (no re-encoding)
        encodeParam->set_audio_codec_name("");
    }
    // Note: For non-auto formats, codec is auto-selected by backend based on output file extension

    // Disable video (extract audio only)
    encodeParam->set_video_codec_name("");

    if (bitrate > 0) {
        encodeParam->set_audio_bit_rate(bitrate * 1000);  // Convert kbps to bps
    }

    return encodeParam;
}

void ExtractAudioPage::OnExtractClicked() {
    // Check if batch mode is active
    if (batchModeHelper->IsBatchMode()) {
        // Batch mode: Add to queue
        QString format = formatWidget->GetFormat();
        if (format.isEmpty() || format == "auto") {
            format = "aac";  // Default format for batch mode
        }
        batchModeHelper->AddToQueue(format);
        return;
    }

    // Single file mode: Extract immediately
    QString inputPath = inputFileSelector->GetFilePath();
    QString outputPath = outputFileSelector->GetFilePath();

    // Create parameters
    EncodeParameter *encodeParam = CreateEncodeParameter();
    ProcessParameter *processParam = new ProcessParameter();

    // Get settings
    QString format = formatWidget->GetFormat();

    // Determine actual format for "auto" mode
    if (format.isEmpty() || format == "auto") {
        // Detect from input file
        QString detectedCodec = DetectAudioCodecFromFile(inputPath);
        format = MapCodecToFormat(detectedCodec);

        // Update output path with detected format
        QFileInfo inputInfo(inputPath);
        QString baseName = inputInfo.completeBaseName();
        QString dirPath = inputInfo.absolutePath();
        outputPath = QString("%1/%2-oc-output.%3").arg(dirPath, baseName, format);
        outputFileSelector->SetFilePath(outputPath);
    }

    // Get current transcoder from main window
    QString transcoderName = TranscoderHelper::GetCurrentTranscoderName(this);

    // Run conversion using ConverterRunner
    converterRunner->RunConversion(inputPath, outputPath, encodeParam, processParam, transcoderName);
}

void ExtractAudioPage::OnExtractFinished(bool success) {
    Q_UNUSED(success);
    // ConverterRunner handles all UI updates and message boxes
    // This slot is kept for potential custom post-processing
}

void ExtractAudioPage::UpdateOutputPath() {
    QString inputPath = inputFileSelector->GetFilePath();
    if (!inputPath.isEmpty()) {
        OpenConverter *mainWindow = qobject_cast<OpenConverter *>(window());
        if (mainWindow && mainWindow->GetSharedData()) {
            QString format = formatWidget->GetFormat();
            if (format.isEmpty() || format == "auto") {
                // Detect audio codec from input file and map to format
                QString detectedCodec = DetectAudioCodecFromFile(inputPath);
                format = MapCodecToFormat(detectedCodec);
            }
            QString outputPath = mainWindow->GetSharedData()->GenerateOutputPath(format);
            outputFileSelector->SetFilePath(outputPath);
            extractButton->setEnabled(true);
        }
    }
}

QString ExtractAudioPage::DetectAudioCodecFromFile(const QString &filePath) {
    Info info;
    // Stable UTF-8 path, mirroring the video player's FFmpeg usage; avoids
    // feeding avformat a pointer into a short-lived toLocal8Bit() buffer.
    std::string path = filePath.toStdString();

    info.send_info(path);
    QuickInfo *quickInfo = info.get_quick_info();

    if (quickInfo && quickInfo->audioIdx >= 0) {
        return QString::fromStdString(quickInfo->audioCodec);
    }

    return QString();  // Return empty string if detection fails
}

QString ExtractAudioPage::MapCodecToFormat(const QString &codec) {
    if (codec.isEmpty()) {
        return "aac";  // Default fallback
    }

    if (codec == "aac") {
        return "aac";
    } else if (codec == "mp3") {
        return "mp3";
    } else if (codec == "pcm_s16le" || codec.startsWith("pcm_")) {
        return "wav";
    } else if (codec == "flac") {
        return "flac";
    } else if (codec == "vorbis") {
        return "ogg";
    } else {
        return "aac";  // Default fallback
    }
}



void ExtractAudioPage::RetranslateUi() {
    // Update all translatable strings
    inputFileSelector->setTitle(tr("Input File"));
    inputFileSelector->SetPlaceholder(tr("Select a video file..."));
    inputFileSelector->RetranslateUi();

    settingsGroupBox->setTitle(tr("Audio Settings"));
    formatLabel->setText(tr("Output Format:"));
    formatWidget->RetranslateUi();
    bitrateLabel->setText(tr("Bitrate:"));
    bitrateWidget->RetranslateUi();

    outputFileSelector->setTitle(tr("Output File"));
    outputFileSelector->SetPlaceholder(tr("Output file path will be generated automatically..."));
    outputFileSelector->RetranslateUi();

    // Update batch widgets
    batchOutputWidget->RetranslateUi();

    // Update button text based on batch mode
    if (batchModeHelper) {
        if (inputFileSelector->IsBatchMode()) {
            extractButton->setText(tr("Add to Queue"));
        } else {
            extractButton->setText(tr("Extract Audio / Add to Queue"));
        }
    } else {
        extractButton->setText(tr("Extract Audio"));
    }
}
