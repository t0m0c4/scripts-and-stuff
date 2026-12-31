#include "LimeTxEngine.h"
#include "MainWindow.h"

#include <lime/LimeSuite.h>

#include <QApplication>
#include <QIcon>

#include <chrono>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--tx-selftest") == 0) {
#ifdef _WIN32
            HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
            if (hOut == nullptr || hOut == INVALID_HANDLE_VALUE) {
                if (AttachConsole(ATTACH_PARENT_PROCESS)) {
                    FILE* fp = nullptr;
                    freopen_s(&fp, "CONOUT$", "w", stdout);
                    freopen_s(&fp, "CONOUT$", "w", stderr);
                }
            }
#endif
            auto devices = tv900::LimeTxEngine::enumerateDevices();
            if (devices.empty()) {
                std::printf("No LimeSDR devices detected\n");
                return 1;
            }
            lms_device_t* dev = nullptr;
            lms_info_str_t h{};
            std::strncpy(h, devices[0].handleString.c_str(), sizeof(h) - 1);
            if (LMS_Open(&dev, h, nullptr) != 0 || !dev) {
                std::printf("LMS_Open failed: %s\n", LMS_GetLastErrorMessage());
                return 2;
            }
            if (LMS_Init(dev) != 0 ||
                LMS_EnableChannel(dev, LMS_CH_TX, 0, true) != 0 ||
                LMS_SetAntenna(dev, LMS_CH_TX, 0, 2) != 0 ||
                LMS_SetSampleRate(dev, tv900::kSampleRate, 0) != 0 ||
                LMS_SetLPFBW(dev, LMS_CH_TX, 0, tv900::kRfBandwidth) != 0 ||
                LMS_SetLOFrequency(dev, LMS_CH_TX, 0, 910.5e6) != 0 ||
                LMS_SetGaindB(dev, LMS_CH_TX, 0, 0) != 0) {
                std::printf("Configure failed: %s\n", LMS_GetLastErrorMessage());
                LMS_Close(dev);
                return 3;
            }
            lms_stream_t st{};
            st.channel = 0;
            st.fifoSize = 1024 * 1024;
            st.throughputVsLatency = 0.5f;
            st.isTx = true;
            st.dataFmt = lms_stream_t::LMS_FMT_I16;
            if (LMS_SetupStream(dev, &st) != 0 || LMS_StartStream(&st) != 0) {
                std::printf("Stream start failed: %s\n", LMS_GetLastErrorMessage());
                LMS_Close(dev);
                return 4;
            }
            std::vector<int16_t> buf(8192 * 2, 0);
            uint64_t totalSent = 0;
            uint64_t underflows = 0;
            double lastRate = 0.0;
            auto t0 = std::chrono::steady_clock::now();
            for (int k = 0; k < 3000; ++k) { // ~2.05 seconds at 12 MSPS
                int r = LMS_SendStream(&st, buf.data(), 8192, nullptr, 500);
                if (r < 0) {
                    std::printf("LMS_SendStream error %d: %s\n", r, LMS_GetLastErrorMessage());
                    break;
                }
                totalSent += static_cast<uint64_t>(r);
                if (k > 100 && k % 300 == 0) {
                    lms_stream_status_t s{};
                    if (LMS_GetStreamStatus(&st, &s) == 0) {
                        underflows += s.underrun;
                        lastRate = s.linkRate / 1e6;
                    }
                }
            }
            double elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            LMS_StopStream(&st);
            LMS_DestroyStream(dev, &st);
            LMS_EnableChannel(dev, LMS_CH_TX, 0, false);
            LMS_Close(dev);
            std::printf("TX Selftest OK! Sent %llu samples in %.2f s (%.2f MSPS) | LinkRate=%.2f MB/s | Underflows=%llu\n",
                        static_cast<unsigned long long>(totalSent), elapsedSec,
                        (elapsedSec > 0.0) ? (totalSent / elapsedSec / 1e6) : 0.0,
                        lastRate,
                        static_cast<unsigned long long>(underflows));
            std::fflush(stdout);
            return (totalSent > 20'000'000 && lastRate > 20.0) ? 0 : 5;
        }
        if (std::strcmp(argv[i], "--probe") == 0) {
#ifdef _WIN32
            HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
            if (hOut == nullptr || hOut == INVALID_HANDLE_VALUE) {
                if (AttachConsole(ATTACH_PARENT_PROCESS)) {
                    FILE* fp = nullptr;
                    freopen_s(&fp, "CONOUT$", "w", stdout);
                    freopen_s(&fp, "CONOUT$", "w", stderr);
                }
            }
#endif
            auto devices = tv900::LimeTxEngine::enumerateDevices();
            std::printf("Detected LimeSDR devices: %zu\n", devices.size());
            for (size_t idx = 0; idx < devices.size(); ++idx) {
                std::printf("  [%zu] %s\n", idx, devices[idx].displayName.c_str());
            }
            if (!devices.empty()) {
                lms_device_t* dev = nullptr;
                lms_info_str_t h{};
                std::strncpy(h, devices[0].handleString.c_str(), sizeof(h) - 1);
                if (LMS_Open(&dev, h, nullptr) == 0 && dev != nullptr) {
                    const lms_dev_info_t* info = LMS_GetDeviceInfo(dev);
                    if (info) {
                        std::printf("Opened OK!\n");
                        std::printf("  Device   : %s\n", info->deviceName);
                        std::printf("  Hardware : %s | Firmware: %s | Gateware: %s\n",
                                    info->hardwareVersion, info->firmwareVersion, info->gatewareVersion);
                        std::printf("  Serial   : 0x%llX\n",
                                    static_cast<unsigned long long>(info->boardSerialNumber));
                    }
                    lms_name_t ants[16];
                    int nAnts = LMS_GetAntennaList(dev, LMS_CH_TX, 0, ants);
                    std::printf("  TX Ants  :");
                    for (int a = 0; a < nAnts; ++a) {
                        std::printf(" [%d]%s", a, ants[a]);
                    }
                    std::printf("\n");
                    LMS_Close(dev);
                } else {
                    std::printf("LMS_Open failed: %s\n", LMS_GetLastErrorMessage());
                    std::fflush(stdout);
                    return 2;
                }
            }
            std::fflush(stdout);
            return devices.empty() ? 1 : 0;
        }
    }

    QApplication app(argc, argv);
    app.setApplicationName("LimeTV900");
    app.setOrganizationName("LimeTV900");
    app.setWindowIcon(QIcon(":/resources/app_icon.png"));

    tv900::MainWindow window;
    window.show();
    return app.exec();
}
