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

#include "../include/converter.h"

#include "../../common/include/logger.h"

#include <exception>

#if defined(ENABLE_BMF)
    #include "../../transcoder/include/transcoder_bmf.h"
#endif
#if defined(ENABLE_FFMPEG)
    #include "../../transcoder/include/transcoder_ffmpeg.h"
#endif
#if defined(ENABLE_FFTOOL)
    #include "../../transcoder/include/transcoder_fftool.h"
#endif

Converter::Converter() {}
/* Receive pointers from widget */
Converter::Converter(ProcessParameter *processParamter,
                     EncodeParameter *encodeParamter)
    : processParameter(processParamter), encodeParameter(encodeParamter) {
// #if defined(USE_BMF)
//     transcoder = new TranscoderBMF(this->processParameter,
//     this->encodeParameter);
// #elif defined(USE_FFMPEG)
//     transcoder = new TranscoderFFmpeg(this->processParameter,
//     this->encodeParameter);
// #elif defined(USE_FFTOOL)
//     transcoder = new TranscoderFFTool(this->processParameter,
//     this->encodeParameter);
// #endif

// Default transcoder
#if defined(ENABLE_FFMPEG)
    transcoder =
        new TranscoderFFmpeg(this->processParameter, this->encodeParameter);
#endif

    this->encodeParameter = encodeParamter;
}

bool Converter::set_transcoder(std::string transcoderName) {
    delete transcoder;
    transcoder = nullptr;

    if (transcoderName == "FFMPEG") {
#if defined(ENABLE_FFMPEG)
        transcoder = new TranscoderFFmpeg(this->processParameter,
                                          this->encodeParameter);
#endif
    } else if (transcoderName == "BMF") {
#if defined(ENABLE_BMF)
        transcoder = new TranscoderBMF(this->processParameter,
                                       this->encodeParameter);
#endif
    } else if (transcoderName == "FFTOOL") {
#if defined(ENABLE_FFTOOL)
        transcoder = new TranscoderFFTool(this->processParameter,
                                          this->encodeParameter);
#endif
    } else {
        Logger::Log("Unknown transcoder name: " + transcoderName, true);
        return false;
    }

    // The name can be recognized while that backend was compiled out.
    // Returning success with a null transcoder used to crash the next call.
    if (!transcoder) {
        Logger::Log("Failed to create transcoder: " + transcoderName, true);
        return false;
    }

    Logger::Log("Using transcoder: " + transcoderName);
    return true;
}

namespace {

void KeepFailureText(std::string &text) {
    const auto start = text.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) {
        text.clear();
        return;
    }
    const auto end = text.find_last_not_of(" \t\r\n");
    text = text.substr(start, end - start + 1);
    constexpr std::string::size_type kMax = 1200;
    if (text.size() > kMax)
        text.erase(0, text.size() - kMax);
}

} // namespace

bool Converter::convert_format(const std::string &src, const std::string &dst,
                               std::string *error) {
    std::string captured;
    bool success = false;
    try {
        // One capture for every caller: pages, the batch queue, and the CLI.
        ErrorCapture capture(captured);
        if (!transcoder) {
            Logger::Log("Conversion requested with no transcoder.", true);
        } else if (src.empty() || dst.empty()) {
            Logger::Log("Conversion requested with an empty path.", true);
        } else {
            success = transcoder->transcode(src, dst);
        }
    } catch (const std::exception &ex) {
        success = false;
        const char *what = ex.what();
        Logger::Log(std::string("Conversion aborted by exception: ") +
                        (what ? what : "std::exception"),
                    true);
        if (captured.empty())
            captured = what ? what : "std::exception";
    } catch (...) {
        success = false;
        Logger::Log("Conversion aborted by an unknown exception.", true);
        if (captured.empty())
            captured = "Unknown exception";
    }

    if (!success && error) {
        KeepFailureText(captured);
        *error = std::move(captured);
    }
    return success;
}

Converter::~Converter() {
    if (transcoder) {
        delete transcoder;
    }
}
