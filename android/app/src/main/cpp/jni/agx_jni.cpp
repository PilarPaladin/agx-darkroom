#include <jni.h>
#include <android/log.h>

#include <agx/dng_loader.h>
#include <agx/dng_types.h>
#include <agx/film_pipeline.h>
#include <agx/stock_types.h>

#include "exif_builder.h"
#include "isobmff_heic_muxer.h"
#include "jpeg_srgb_encoder.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr const char* kLogTag = "AgxDarkroomJNI";

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, kLogTag, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, kLogTag, __VA_ARGS__)

std::string jstringToStd(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* utf = env->GetStringUTFChars(s, nullptr);
    if (!utf) return {};
    std::string out(utf);
    env->ReleaseStringUTFChars(s, utf);
    return out;
}

jbyteArray vecToJByteArray(JNIEnv* env, const std::vector<uint8_t>& v) {
    jbyteArray arr = env->NewByteArray(static_cast<jsize>(v.size()));
    if (!arr) return nullptr;
    if (!v.empty()) {
        env->SetByteArrayRegion(arr, 0, static_cast<jsize>(v.size()),
                                reinterpret_cast<const jbyte*>(v.data()));
    }
    return arr;
}

jbyteArray u16VecToJByteArray(JNIEnv* env, const std::vector<uint16_t>& v) {
    const jsize byteLen = static_cast<jsize>(v.size() * sizeof(uint16_t));
    jbyteArray arr = env->NewByteArray(byteLen);
    if (!arr) return nullptr;
    if (byteLen > 0) {
        env->SetByteArrayRegion(arr, 0, byteLen,
                                reinterpret_cast<const jbyte*>(v.data()));
    }
    return arr;
}

agx::FilmPipeline* fromHandle(jlong handle) {
    return reinterpret_cast<agx::FilmPipeline*>(handle);
}

agx::DarkroomParams buildParams(
    jint stockId,
    jint wbMode,
    jint emulsionMode,
    jint xrayStage,
    jint outputTarget,
    jint renderScale,
    jint roiX,
    jint roiY,
    jint roiW,
    jint roiH,
    jfloat exposureEv,
    jfloat halationStrength,
    jfloat grainStrength,
    jfloat tempShiftK,
    jfloat tintShift,
    jfloat enlargerC,
    jfloat enlargerM,
    jfloat enlargerY,
    jint mcSeed) {

    agx::DarkroomParams p{};
    p.stock = static_cast<agx::StockId>(std::clamp(stockId, 0, static_cast<jint>(agx::StockId::COUNT) - 1));
    p.wbMode = static_cast<agx::WbMode>(wbMode == 1 ? 1 : 0);
    p.emulsionMode = static_cast<agx::EmulsionMode>(emulsionMode == 1 ? 1 : 0);
    p.xrayStage = static_cast<agx::XRayStage>(std::clamp(xrayStage, 0, 3));
    p.outputTarget = static_cast<agx::OutputTarget>(std::clamp(outputTarget, 0, 2));
    p.renderScale = static_cast<agx::RenderScale>(std::clamp(renderScale, 0, 2));
    p.roi.x = roiX > 0 ? static_cast<uint32_t>(roiX) : 0u;
    p.roi.y = roiY > 0 ? static_cast<uint32_t>(roiY) : 0u;
    p.roi.width = roiW > 0 ? static_cast<uint32_t>(roiW) : 0u;
    p.roi.height = roiH > 0 ? static_cast<uint32_t>(roiH) : 0u;
    p.exposureEv = exposureEv;
    p.halationStrength = halationStrength;
    p.grainStrength = grainStrength;
    p.tempShiftK = tempShiftK;
    p.tintShift = tintShift;
    p.enlargerC = enlargerC;
    p.enlargerM = enlargerM;
    p.enlargerY = enlargerY;
    p.mcSeed = static_cast<uint32_t>(mcSeed);
    return p;
}

jobject buildMetadataJObject(JNIEnv* env, const agx::DngMetadata& m, const std::string& error) {
    jclass cls = env->FindClass("com/agxdarkroom/nativebridge/NativeDngMetadata");
    if (!cls) return nullptr;
    jmethodID ctor = env->GetMethodID(
        cls, "<init>",
        "(ZLjava/lang/String;IIIIIIILjava/lang/String;Ljava/lang/String;FIFF)V");
    if (!ctor) return nullptr;

    jstring jErr = env->NewStringUTF(error.c_str());
    jstring jMake = env->NewStringUTF(m.make.c_str());
    jstring jModel = env->NewStringUTF(m.model.c_str());

    jobject obj = env->NewObject(
        cls, ctor,
        error.empty() ? JNI_TRUE : JNI_FALSE,
        jErr,
        static_cast<jint>(m.width),
        static_cast<jint>(m.height),
        static_cast<jint>(m.orientation),
        static_cast<jint>(m.photometric),
        static_cast<jint>(m.compression),
        static_cast<jint>(m.samplesPerPixel),
        static_cast<jint>(m.opcodeList2GainMaps.size()),
        jMake,
        jModel,
        m.exposureTimeSec,
        static_cast<jint>(m.iso),
        m.fNumber,
        m.focalLengthMm);

    env->DeleteLocalRef(jErr);
    env->DeleteLocalRef(jMake);
    env->DeleteLocalRef(jModel);
    env->DeleteLocalRef(cls);
    return obj;
}

} // namespace

extern "C" {

JNIEXPORT jlong JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeCreatePipeline(JNIEnv* env, jobject) {
    auto pipeline = std::make_unique<agx::FilmPipeline>();
    std::string err;
    if (!pipeline->initialize(&err)) {
        LOGE("FilmPipeline::initialize failed: %s", err.c_str());
        return 0;
    }
    LOGI("FilmPipeline initialized on GPU: %s", pipeline->deviceName().c_str());
    return reinterpret_cast<jlong>(pipeline.release());
}

JNIEXPORT void JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeDestroyPipeline(JNIEnv*, jobject, jlong handle) {
    auto* pipeline = fromHandle(handle);
    if (pipeline) {
        pipeline->shutdown();
        delete pipeline;
    }
}

JNIEXPORT jstring JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeGetGpuName(JNIEnv* env, jobject, jlong handle) {
    auto* pipeline = fromHandle(handle);
    if (!pipeline) return env->NewStringUTF("Unavailable");
    return env->NewStringUTF(pipeline->deviceName().c_str());
}

JNIEXPORT jobject JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeLoadDngFile(
    JNIEnv* env, jobject, jlong handle, jstring filePath) {

    auto* pipeline = fromHandle(handle);
    agx::DngMetadata emptyMeta{};
    if (!pipeline) {
        return buildMetadataJObject(env, emptyMeta, "Pipeline not initialized");
    }

    const std::string path = jstringToStd(env, filePath);
    agx::DngLoadResult dng = agx::loadDngFromFile(path);
    if (!dng.ok) {
        LOGE("loadDngFromFile(%s) failed: %s", path.c_str(), dng.error.c_str());
        return buildMetadataJObject(env, emptyMeta, dng.error);
    }

    std::string err;
    if (!pipeline->loadNegative(dng.image, &err)) {
        LOGE("loadNegative failed: %s", err.c_str());
        return buildMetadataJObject(env, dng.image.meta, err);
    }

    return buildMetadataJObject(env, pipeline->activeMetadata(), "");
}

JNIEXPORT jobject JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeLoadSyntheticNegative(
    JNIEnv* env, jobject, jlong handle, jint width, jint height) {

    auto* pipeline = fromHandle(handle);
    agx::DngMetadata emptyMeta{};
    if (!pipeline) {
        return buildMetadataJObject(env, emptyMeta, "Pipeline not initialized");
    }

    const uint32_t w = width > 0 ? static_cast<uint32_t>(width) : 1280u;
    const uint32_t h = height > 0 ? static_cast<uint32_t>(height) : 960u;
    agx::RawImage synthetic = agx::makeSyntheticBayerTestImage(w, h);
    std::string err;
    if (!pipeline->loadNegative(synthetic, &err)) {
        return buildMetadataJObject(env, synthetic.meta, err);
    }
    return buildMetadataJObject(env, pipeline->activeMetadata(), "");
}

JNIEXPORT jobject JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeRender(
    JNIEnv* env,
    jobject,
    jlong handle,
    jint stockId,
    jint wbMode,
    jint emulsionMode,
    jint xrayStage,
    jint outputTarget,
    jint renderScale,
    jint roiX,
    jint roiY,
    jint roiW,
    jint roiH,
    jfloat exposureEv,
    jfloat halationStrength,
    jfloat grainStrength,
    jfloat tempShiftK,
    jfloat tintShift,
    jfloat enlargerC,
    jfloat enlargerM,
    jfloat enlargerY,
    jint mcSeed,
    jint gpuPriority,
    jobject tileCallback) {

    auto* pipeline = fromHandle(handle);
    jclass resCls = env->FindClass("com/agxdarkroom/nativebridge/NativeRenderResult");
    jmethodID resCtor = env->GetMethodID(
        resCls, "<init>",
        "(ZLjava/lang/String;III[B[B[B[BFFFFFIZLjava/lang/String;)V");

    if (!pipeline) {
        jstring jErr = env->NewStringUTF("Pipeline handle is null");
        jstring jGpu = env->NewStringUTF("");
        jobject obj = env->NewObject(
            resCls, resCtor, JNI_FALSE, jErr, 0, 0, outputTarget,
            nullptr, nullptr, nullptr, nullptr,
            0.f, 0.f, 0.f, 0.f, 0.f, 0, JNI_FALSE, jGpu);
        env->DeleteLocalRef(jErr);
        env->DeleteLocalRef(jGpu);
        env->DeleteLocalRef(resCls);
        return obj;
    }

    const agx::DarkroomParams params = buildParams(
        stockId, wbMode, emulsionMode, xrayStage, outputTarget, renderScale,
        roiX, roiY, roiW, roiH, exposureEv, halationStrength, grainStrength,
        tempShiftK, tintShift, enlargerC, enlargerM, enlargerY, mcSeed);
    const auto priority = static_cast<agx::GpuPriority>(gpuPriority == 1 ? 1 : 0);

    jmethodID onTileMethod = nullptr;
    if (tileCallback) {
        jclass cbCls = env->GetObjectClass(tileCallback);
        onTileMethod = env->GetMethodID(cbCls, "onTileCompleted", "(IIIIIIF[B)V");
        env->DeleteLocalRef(cbCls);
    }

    std::function<void(const agx::TileProgressEvent&, const uint8_t*)> cb = nullptr;
    if (tileCallback && onTileMethod) {
        cb = [&](const agx::TileProgressEvent& ev, const uint8_t* tileRgba8) {
            jbyteArray tileBytes = nullptr;
            if (tileRgba8 && ev.tileW > 0 && ev.tileH > 0) {
                const jsize len = static_cast<jsize>(static_cast<size_t>(ev.tileW) * ev.tileH * 4);
                tileBytes = env->NewByteArray(len);
                if (tileBytes) {
                    env->SetByteArrayRegion(tileBytes, 0, len, reinterpret_cast<const jbyte*>(tileRgba8));
                }
            }
            env->CallVoidMethod(
                tileCallback, onTileMethod,
                static_cast<jint>(ev.tileX),
                static_cast<jint>(ev.tileY),
                static_cast<jint>(ev.tileW),
                static_cast<jint>(ev.tileH),
                static_cast<jint>(ev.completedTiles),
                static_cast<jint>(ev.totalTiles),
                ev.gpuDurationMs,
                tileBytes);
            if (tileBytes) {
                env->DeleteLocalRef(tileBytes);
            }
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            }
        };
    }

    agx::FrameOutput out = pipeline->render(params, priority, cb);

    jstring jErr = env->NewStringUTF(out.error.c_str());
    jstring jGpu = env->NewStringUTF(out.telemetry.gpuName.c_str());
    jbyteArray jRgba8 = out.rgba8.empty() ? nullptr : vecToJByteArray(env, out.rgba8);
    jbyteArray jRgb8 = out.rgb8.empty() ? nullptr : vecToJByteArray(env, out.rgb8);
    jbyteArray jP010Y = out.p010Y.empty() ? nullptr : u16VecToJByteArray(env, out.p010Y);
    jbyteArray jP010UV = out.p010UV.empty() ? nullptr : u16VecToJByteArray(env, out.p010UV);

    jobject resultObj = env->NewObject(
        resCls, resCtor,
        out.ok ? JNI_TRUE : JNI_FALSE,
        jErr,
        static_cast<jint>(out.width),
        static_cast<jint>(out.height),
        static_cast<jint>(out.target),
        jRgba8,
        jRgb8,
        jP010Y,
        jP010UV,
        out.telemetry.pass1Ms,
        out.telemetry.pass2Ms,
        out.telemetry.pass3Ms,
        out.telemetry.pass4Ms,
        out.telemetry.totalMs,
        static_cast<jint>(out.telemetry.tilesCompleted),
        out.telemetry.cancelled ? JNI_TRUE : JNI_FALSE,
        jGpu);

    if (jRgba8) env->DeleteLocalRef(jRgba8);
    if (jRgb8) env->DeleteLocalRef(jRgb8);
    if (jP010Y) env->DeleteLocalRef(jP010Y);
    if (jP010UV) env->DeleteLocalRef(jP010UV);
    env->DeleteLocalRef(jErr);
    env->DeleteLocalRef(jGpu);
    env->DeleteLocalRef(resCls);
    return resultObj;
}

JNIEXPORT void JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeCancelCurrentRender(
    JNIEnv*, jobject, jlong handle) {
    if (auto* pipeline = fromHandle(handle)) {
        pipeline->cancelCurrentRender();
    }
}

JNIEXPORT void JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeSetForegroundActive(
    JNIEnv*, jobject, jlong handle, jboolean active) {
    if (auto* pipeline = fromHandle(handle)) {
        pipeline->setForegroundActive(active == JNI_TRUE);
    }
}

JNIEXPORT jobject JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeBakeViewfinderLut3D(
    JNIEnv* env, jobject, jlong handle, jint stockId, jfloat exposureEv) {

    jclass cls = env->FindClass("com/agxdarkroom/nativebridge/NativeLut3D");
    jmethodID ctor = env->GetMethodID(cls, "<init>", "(I[BF)V");

    auto* pipeline = fromHandle(handle);
    if (!pipeline) {
        jobject emptyObj = env->NewObject(cls, ctor, 33, nullptr, 0.0f);
        env->DeleteLocalRef(cls);
        return emptyObj;
    }

    const auto stock = static_cast<agx::StockId>(
        std::clamp(stockId, 0, static_cast<jint>(agx::StockId::COUNT) - 1));
    agx::Lut3DData lut = pipeline->bakeViewfinderLut3D(stock, exposureEv);
    jbyteArray jData = lut.rgba8.empty() ? nullptr : vecToJByteArray(env, lut.rgba8);
    jobject obj = env->NewObject(cls, ctor, static_cast<jint>(lut.size), jData, lut.gpuDurationMs);
    if (jData) env->DeleteLocalRef(jData);
    env->DeleteLocalRef(cls);
    return obj;
}

JNIEXPORT jbyteArray JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeMuxHeicP3(
    JNIEnv* env,
    jobject,
    jbyteArray csdAnnexB,
    jbyteArray idrAnnexB,
    jint width,
    jint height,
    jint orientation,
    jstring make,
    jstring model,
    jstring stockName,
    jstring emulsionMode,
    jfloat exposureTimeSec,
    jfloat fNumber,
    jint iso,
    jfloat focalLengthMm) {

    if (!idrAnnexB || width <= 0 || height <= 0) {
        return nullptr;
    }

    jbyte* idrPtr = env->GetByteArrayElements(idrAnnexB, nullptr);
    const jsize idrLen = env->GetArrayLength(idrAnnexB);

    jbyte* csdPtr = nullptr;
    jsize csdLen = 0;
    if (csdAnnexB) {
        csdPtr = env->GetByteArrayElements(csdAnnexB, nullptr);
        csdLen = env->GetArrayLength(csdAnnexB);
    }

    agx::android_export::HeicMuxInput in{};
    in.hevcAnnexBData = reinterpret_cast<const uint8_t*>(idrPtr);
    in.hevcAnnexBSize = static_cast<size_t>(idrLen);
    in.csdAnnexBData = csdPtr ? reinterpret_cast<const uint8_t*>(csdPtr) : nullptr;
    in.csdAnnexBSize = static_cast<size_t>(csdLen);
    in.width = static_cast<uint32_t>(width);
    in.height = static_cast<uint32_t>(height);
    in.exifOrientation = static_cast<uint16_t>(orientation > 0 ? orientation : 1);
    in.bitDepth = 10;
    in.exifMeta.make = jstringToStd(env, make);
    in.exifMeta.model = jstringToStd(env, model);
    in.exifMeta.stockName = jstringToStd(env, stockName);
    in.exifMeta.emulsionMode = jstringToStd(env, emulsionMode);
    in.exifMeta.exposureTimeSec = exposureTimeSec;
    in.exifMeta.fNumber = fNumber;
    in.exifMeta.iso = iso > 0 ? static_cast<uint32_t>(iso) : 0u;
    in.exifMeta.focalLengthMm = focalLengthMm;

    auto res = agx::android_export::muxHevcMain10ToDisplayP3Heic(in);

    env->ReleaseByteArrayElements(idrAnnexB, idrPtr, JNI_ABORT);
    if (csdAnnexB && csdPtr) {
        env->ReleaseByteArrayElements(csdAnnexB, csdPtr, JNI_ABORT);
    }

    if (!res.ok) {
        LOGE("muxHevcMain10ToDisplayP3Heic failed: %s", res.error.c_str());
        return nullptr;
    }
    return vecToJByteArray(env, res.heicBytes);
}

JNIEXPORT jbyteArray JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeMuxTiledHeicP3(
    JNIEnv* env,
    jobject,
    jbyteArray csdAnnexB,
    jobjectArray tileIdrsAnnexB,
    jint tileWidth,
    jint tileHeight,
    jint gridCols,
    jint gridRows,
    jint outputWidth,
    jint outputHeight,
    jint bitDepth,
    jint orientation,
    jstring make,
    jstring model,
    jstring stockName,
    jstring emulsionMode,
    jfloat exposureTimeSec,
    jfloat fNumber,
    jint iso,
    jfloat focalLengthMm) {

    if (!tileIdrsAnnexB || tileWidth <= 0 || tileHeight <= 0 ||
        gridCols <= 0 || gridRows <= 0 || outputWidth <= 0 || outputHeight <= 0) {
        return nullptr;
    }

    const jsize tileCount = env->GetArrayLength(tileIdrsAnnexB);
    if (tileCount != gridCols * gridRows) {
        LOGE("nativeMuxTiledHeicP3: tileCount (%d) != gridCols*gridRows (%d)",
             static_cast<int>(tileCount), static_cast<int>(gridCols * gridRows));
        return nullptr;
    }

    jbyte* csdPtr = nullptr;
    jsize csdLen = 0;
    if (csdAnnexB) {
        csdPtr = env->GetByteArrayElements(csdAnnexB, nullptr);
        csdLen = env->GetArrayLength(csdAnnexB);
    }

    std::vector<jbyteArray> tileArrays(static_cast<size_t>(tileCount), nullptr);
    std::vector<jbyte*> tilePtrs(static_cast<size_t>(tileCount), nullptr);
    agx::android_export::HeicTiledMuxInput in{};
    in.csdAnnexBData = csdPtr ? reinterpret_cast<const uint8_t*>(csdPtr) : nullptr;
    in.csdAnnexBSize = static_cast<size_t>(csdLen);
    in.tileWidth = static_cast<uint32_t>(tileWidth);
    in.tileHeight = static_cast<uint32_t>(tileHeight);
    in.gridCols = static_cast<uint32_t>(gridCols);
    in.gridRows = static_cast<uint32_t>(gridRows);
    in.outputWidth = static_cast<uint32_t>(outputWidth);
    in.outputHeight = static_cast<uint32_t>(outputHeight);
    in.exifOrientation = static_cast<uint16_t>(orientation > 0 ? orientation : 1);
    in.bitDepth = (bitDepth == 8) ? 8 : 10;
    in.exifMeta.make = jstringToStd(env, make);
    in.exifMeta.model = jstringToStd(env, model);
    in.exifMeta.stockName = jstringToStd(env, stockName);
    in.exifMeta.emulsionMode = jstringToStd(env, emulsionMode);
    in.exifMeta.exposureTimeSec = exposureTimeSec;
    in.exifMeta.fNumber = fNumber;
    in.exifMeta.iso = iso > 0 ? static_cast<uint32_t>(iso) : 0u;
    in.exifMeta.focalLengthMm = focalLengthMm;
    in.tiles.resize(static_cast<size_t>(tileCount));

    bool allValid = true;
    for (jsize i = 0; i < tileCount; ++i) {
        auto arr = static_cast<jbyteArray>(env->GetObjectArrayElement(tileIdrsAnnexB, i));
        tileArrays[static_cast<size_t>(i)] = arr;
        if (!arr) {
            allValid = false;
            break;
        }
        jbyte* ptr = env->GetByteArrayElements(arr, nullptr);
        tilePtrs[static_cast<size_t>(i)] = ptr;
        in.tiles[static_cast<size_t>(i)].annexBData = reinterpret_cast<const uint8_t*>(ptr);
        in.tiles[static_cast<size_t>(i)].annexBSize = static_cast<size_t>(env->GetArrayLength(arr));
    }

    agx::android_export::HeicMuxResult res{};
    if (allValid) {
        res = agx::android_export::muxTiledHevcMain10ToDisplayP3Heic(in);
    } else {
        res.error = "Null tile array element";
    }

    for (jsize i = 0; i < tileCount; ++i) {
        const size_t idx = static_cast<size_t>(i);
        if (tileArrays[idx] && tilePtrs[idx]) {
            env->ReleaseByteArrayElements(tileArrays[idx], tilePtrs[idx], JNI_ABORT);
        }
        if (tileArrays[idx]) {
            env->DeleteLocalRef(tileArrays[idx]);
        }
    }
    if (csdAnnexB && csdPtr) {
        env->ReleaseByteArrayElements(csdAnnexB, csdPtr, JNI_ABORT);
    }

    if (!res.ok) {
        LOGE("muxTiledHevcMain10ToDisplayP3Heic failed: %s", res.error.c_str());
        return nullptr;
    }
    return vecToJByteArray(env, res.heicBytes);
}

JNIEXPORT jbyteArray JNICALL
Java_com_agxdarkroom_nativebridge_AgxNativeBridge_nativeEncodeJpegSrgb(
    JNIEnv* env,
    jobject,
    jbyteArray rgb8Data,
    jint width,
    jint height,
    jint quality,
    jint orientation,
    jstring make,
    jstring model,
    jstring stockName,
    jstring emulsionMode,
    jfloat exposureTimeSec,
    jfloat fNumber,
    jint iso,
    jfloat focalLengthMm) {

    if (!rgb8Data || width <= 0 || height <= 0) {
        return nullptr;
    }

    jbyte* rgbPtr = env->GetByteArrayElements(rgb8Data, nullptr);
    const jsize rgbLen = env->GetArrayLength(rgb8Data);
    const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height) * 3;
    if (static_cast<size_t>(rgbLen) < expected) {
        env->ReleaseByteArrayElements(rgb8Data, rgbPtr, JNI_ABORT);
        LOGE("RGB8 buffer too small for JPEG encoding");
        return nullptr;
    }

    agx::android_export::ExifExportMeta meta{};
    meta.make = jstringToStd(env, make);
    meta.model = jstringToStd(env, model);
    meta.stockName = jstringToStd(env, stockName);
    meta.emulsionMode = jstringToStd(env, emulsionMode);
    meta.orientation = static_cast<uint16_t>(orientation > 0 ? orientation : 1);
    meta.exposureTimeSec = exposureTimeSec;
    meta.fNumber = fNumber;
    meta.iso = iso > 0 ? static_cast<uint32_t>(iso) : 0u;
    meta.focalLengthMm = focalLengthMm;
    meta.isSrgbColorSpace = true;

    auto res = agx::android_export::encodeSrgbJpeg(
        reinterpret_cast<const uint8_t*>(rgbPtr),
        static_cast<uint32_t>(width),
        static_cast<uint32_t>(height),
        quality,
        meta);

    env->ReleaseByteArrayElements(rgb8Data, rgbPtr, JNI_ABORT);

    if (!res.ok) {
        LOGE("encodeSrgbJpeg failed: %s", res.error.c_str());
        return nullptr;
    }
    return vecToJByteArray(env, res.jpegBytes);
}

} // extern "C"
