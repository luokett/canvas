#include <windows.h>
#include <shellapi.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>

namespace {
constexpr DWORD kVideoStream = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
constexpr UINT32 kDefaultWidth = 2560;
constexpr UINT32 kDefaultHeight = 1440;
constexpr UINT32 kDefaultFps = 60;
const GUID kVideoProcessorMft = {
    0x88753b26, 0x5b24, 0x49bd, {0xb2, 0xe7, 0x0c, 0x44, 0x5c, 0x78, 0xc9, 0x82}
};

HRESULT setVideoSize(IMFMediaType *type, UINT32 width, UINT32 height)
{
    return MFSetAttributeSize(type, MF_MT_FRAME_SIZE, width, height);
}

HRESULT setFrameRate(IMFMediaType *type, UINT32 numerator, UINT32 denominator)
{
    return MFSetAttributeRatio(type, MF_MT_FRAME_RATE, numerator, denominator);
}

bool parsePositive(const wchar_t *text, UINT32 *value)
{
    if (!text || !value || !*text) return false;
    wchar_t *end = nullptr;
    const unsigned long parsed = std::wcstoul(text, &end, 10);
    if (end == text || *end != L' ' && *end != L'\0' || parsed == 0 || parsed > 100000) return false;
    *value = static_cast<UINT32>(parsed);
    return true;
}

UINT32 evenDimension(double value)
{
    const auto rounded = static_cast<UINT32>(std::max(2.0, std::floor(value / 2.0) * 2.0));
    return rounded > 2 ? rounded : 2;
}
}

int main()
{
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;
    if (argc < 3) return 2;

    UINT32 requestedWidth = kDefaultWidth;
    UINT32 requestedHeight = kDefaultHeight;
    UINT32 requestedFps = kDefaultFps;
    if (argc >= 6) {
        parsePositive(argv[3], &requestedWidth);
        parsePositive(argv[4], &requestedHeight);
        parsePositive(argv[5], &requestedFps);
    }

    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) return 3;
    if (FAILED(MFStartup(MF_VERSION))) {
        CoUninitialize();
        return 4;
    }

    IMFAttributes *readerAttributes = nullptr;
    IMFSourceReader *reader = nullptr;
    IMFSinkWriter *writer = nullptr;
    IMFMediaType *nativeType = nullptr;
    IMFMediaType *sourceType = nullptr;
    IMFMediaType *processorOutputType = nullptr;
    IMFTransform *processor = nullptr;
    IMFMediaType *inputType = nullptr;
    IMFMediaType *outputType = nullptr;
    DWORD outputStream = 0;
    HRESULT result = MFCreateAttributes(&readerAttributes, 2);
    if (SUCCEEDED(result)) result = readerAttributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    if (SUCCEEDED(result)) result = MFCreateSourceReaderFromURL(argv[1], readerAttributes, &reader);
    if (SUCCEEDED(result)) result = reader->GetNativeMediaType(kVideoStream, 0, &nativeType);

    UINT32 sourceWidth = requestedWidth;
    UINT32 sourceHeight = requestedHeight;
    UINT32 sourceRateNumerator = kDefaultFps;
    UINT32 sourceRateDenominator = 1;
    if (SUCCEEDED(result)) {
        MFGetAttributeSize(nativeType, MF_MT_FRAME_SIZE, &sourceWidth, &sourceHeight);
        MFGetAttributeRatio(nativeType, MF_MT_FRAME_RATE, &sourceRateNumerator, &sourceRateDenominator);
        if (!sourceRateNumerator || !sourceRateDenominator) {
            sourceRateNumerator = kDefaultFps;
            sourceRateDenominator = 1;
        }
    }

    const double widthScale = sourceWidth > 0
        ? static_cast<double>(requestedWidth) / sourceWidth : 1.0;
    const double heightScale = sourceHeight > 0
        ? static_cast<double>(requestedHeight) / sourceHeight : 1.0;
    const double scale = std::min(1.0, std::min(widthScale, heightScale));
    const UINT32 proxyWidth = evenDimension(sourceWidth * scale);
    const UINT32 proxyHeight = evenDimension(sourceHeight * scale);
    const double sourceFps = static_cast<double>(sourceRateNumerator) / sourceRateDenominator;
    const double outputFps = std::min(sourceFps, static_cast<double>(requestedFps));
    UINT32 frameRateNumerator = sourceRateNumerator;
    UINT32 frameRateDenominator = sourceRateDenominator;
    if (sourceFps > static_cast<double>(requestedFps)) {
        frameRateNumerator = requestedFps;
        frameRateDenominator = 1;
    }

    if (SUCCEEDED(result)) result = MFCreateMediaType(&inputType);
    if (SUCCEEDED(result)) result = inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(result)) result = inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    // Keep decoder negotiation on the source-native frame size/rate. The
    // source reader cannot resize by changing its decoder media type alone.
    if (SUCCEEDED(result)) result = reader->SetCurrentMediaType(kVideoStream, nullptr, inputType);
    if (FAILED(result)) std::wcerr << L"reader type: 0x" << std::hex << static_cast<unsigned long>(result) << std::endl;
    if (SUCCEEDED(result)) result = reader->GetCurrentMediaType(kVideoStream, &sourceType);
    if (SUCCEEDED(result)) result = CoCreateInstance(kVideoProcessorMft, nullptr, CLSCTX_INPROC_SERVER,
                                                     IID_PPV_ARGS(&processor));
    if (SUCCEEDED(result)) result = processor->SetInputType(0, sourceType, 0);
    if (SUCCEEDED(result)) result = MFCreateMediaType(&processorOutputType);
    if (SUCCEEDED(result)) result = processorOutputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(result)) result = processorOutputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (SUCCEEDED(result)) result = setVideoSize(processorOutputType, proxyWidth, proxyHeight);
    if (SUCCEEDED(result)) result = setFrameRate(processorOutputType, frameRateNumerator, frameRateDenominator);
    if (SUCCEEDED(result)) result = MFSetAttributeRatio(processorOutputType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(result)) result = processorOutputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(result)) result = processor->SetOutputType(0, processorOutputType, 0);
    if (SUCCEEDED(result)) {
        inputType->Release();
        inputType = nullptr;
        result = MFCreateMediaType(&inputType);
    }
    if (SUCCEEDED(result)) result = inputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(result)) result = inputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (SUCCEEDED(result)) result = setVideoSize(inputType, proxyWidth, proxyHeight);
    if (SUCCEEDED(result)) result = setFrameRate(inputType, frameRateNumerator, frameRateDenominator);
    if (SUCCEEDED(result)) result = MFSetAttributeRatio(inputType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(result)) result = inputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (SUCCEEDED(result)) result = MFCreateSinkWriterFromURL(argv[2], nullptr, nullptr, &writer);
    if (FAILED(result)) std::wcerr << L"sink create: 0x" << std::hex << static_cast<unsigned long>(result) << std::endl;
    if (SUCCEEDED(result)) result = MFCreateMediaType(&outputType);
    if (SUCCEEDED(result)) result = outputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(result)) result = outputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    if (SUCCEEDED(result)) result = setVideoSize(outputType, proxyWidth, proxyHeight);
    if (SUCCEEDED(result)) result = setFrameRate(outputType, frameRateNumerator, frameRateDenominator);
    if (SUCCEEDED(result)) result = MFSetAttributeRatio(outputType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (SUCCEEDED(result)) result = outputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    UINT32 sourceBitrate = 0;
    if (nativeType) nativeType->GetUINT32(MF_MT_AVG_BITRATE, &sourceBitrate);
    const double pixelRatio = static_cast<double>(proxyWidth) * proxyHeight / (2560.0 * 1440.0);
    const double sourcePixelRatio = static_cast<double>(sourceWidth) * sourceHeight / (2560.0 * 1440.0);
    const double sourceScaledBitrate = sourceBitrate > 0 && sourcePixelRatio > 0.0
        ? static_cast<double>(sourceBitrate) * pixelRatio / sourcePixelRatio : 0.0;
    // Keep enough bits for fine detail. The old formula scaled bitrate by FPS,
    // which made a 30 FPS 2K source unnecessarily soft.
    const double qualityBitrate = 16000000.0 * pixelRatio;
    const UINT32 bitrate = static_cast<UINT32>(std::clamp(
        std::max(qualityBitrate, sourceScaledBitrate), 6000000.0, 50000000.0));
    if (SUCCEEDED(result)) result = outputType->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
    if (SUCCEEDED(result)) result = outputType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
    if (SUCCEEDED(result)) result = writer->AddStream(outputType, &outputStream);
    if (FAILED(result)) std::wcerr << L"add stream: 0x" << std::hex << static_cast<unsigned long>(result) << std::endl;
    if (SUCCEEDED(result)) result = writer->SetInputMediaType(outputStream, inputType, nullptr);
    if (FAILED(result)) std::wcerr << L"writer input: 0x" << std::hex << static_cast<unsigned long>(result) << std::endl;
    if (SUCCEEDED(result)) result = writer->BeginWriting();

    const bool reduceFrameRate = sourceFps > outputFps + 0.01;
    const LONGLONG outputInterval = outputFps > 0.0
        ? static_cast<LONGLONG>(10000000.0 / outputFps) : 0;
    LONGLONG nextOutputTimestamp = -1;
    if (SUCCEEDED(result)) {
        processor->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        processor->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        while (true) {
            DWORD streamIndex = 0;
            DWORD flags = 0;
            LONGLONG timestamp = 0;
            IMFSample *sample = nullptr;
            result = reader->ReadSample(kVideoStream, 0, &streamIndex, &flags, &timestamp, &sample);
            if (sample) {
                bool keepSample = true;
                if (reduceFrameRate && outputInterval > 0) {
                    if (nextOutputTimestamp < 0) nextOutputTimestamp = timestamp;
                    keepSample = timestamp >= nextOutputTimestamp;
                    if (keepSample) nextOutputTimestamp = timestamp + outputInterval;
                }
                if (keepSample && SUCCEEDED(result)) result = processor->ProcessInput(0, sample, 0);
                sample->Release();
            }
            if (SUCCEEDED(result)) {
                MFT_OUTPUT_STREAM_INFO outputInfo{};
                result = processor->GetOutputStreamInfo(0, &outputInfo);
                while (SUCCEEDED(result)) {
                    IMFSample *outputSample = nullptr;
                    if (!(outputInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)) {
                        result = MFCreateSample(&outputSample);
                        IMFMediaBuffer *buffer = nullptr;
                        if (SUCCEEDED(result)) result = MFCreateMemoryBuffer(outputInfo.cbSize, &buffer);
                        if (SUCCEEDED(result)) result = outputSample->AddBuffer(buffer);
                        if (buffer) buffer->Release();
                    }
                    MFT_OUTPUT_DATA_BUFFER output{0, outputSample, 0, nullptr};
                    DWORD status = 0;
                    const HRESULT outputResult = processor->ProcessOutput(0, 1, &output, &status);
                    if (outputSample && outputResult == MF_E_TRANSFORM_NEED_MORE_INPUT) outputSample->Release();
                    if (outputResult == MF_E_TRANSFORM_NEED_MORE_INPUT) break;
                    if (FAILED(outputResult)) { result = outputResult; break; }
                    if (output.pSample) {
                        if (output.pSample->GetSampleTime(&timestamp) != S_OK) {
                            output.pSample->SetSampleTime(timestamp);
                        }
                        result = writer->WriteSample(outputStream, output.pSample);
                        output.pSample->Release();
                    }
                    if (FAILED(result)) break;
                }
            }
            if (FAILED(result) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        }
    }

    if (FAILED(result)) {
        std::wcerr << L"MF proxy generation failed: 0x" << std::hex << static_cast<unsigned long>(result) << std::endl;
    }
    if (writer) {
        if (SUCCEEDED(result)) result = writer->Finalize();
        writer->Release();
    }
    if (outputType) outputType->Release();
    if (processorOutputType) processorOutputType->Release();
    if (processor) processor->Release();
    if (sourceType) sourceType->Release();
    if (inputType) inputType->Release();
    if (nativeType) nativeType->Release();
    if (reader) reader->Release();
    if (readerAttributes) readerAttributes->Release();
    MFShutdown();
    CoUninitialize();
    return FAILED(result) ? 1 : 0;
}
