#include "ServerApp.h"
#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#include <atomic>
#include <system_error>

bool ServerApp::Initialize(std::uint16_t port) {
    if (initialized) { //중복 초기화 방지
        return false;
    }

    if (port == 0) { //고정 접속 포트로 사용할 값인지 확인
        return false;
    }

    if (!network.Initialize(port)) {
        return false;
    }

    this->port = port;
    room = RoomState{}; //방 상태 초기화
    network.AttachLobby(room);
    // 네트워크 루프가 통신과 고정 간격 이동 상태를 관리한다.
    // GameThread 구현 시 접속 대기 스레드보다 먼저 시작
    // 중간 실패 시 생성된 자원만 정리하고 false 반환

    initialized = true;
    return true;
}

bool ServerApp::Run() {
    if (!initialized) { //초기화 완료 후 실행
        return false;
    }

    std::cout << "Server listening on port " << port << ".\n";
    std::cout << "Press Enter to stop." << std::endl;
    std::atomic<bool> finished{ false };
    bool success = false;
    std::thread acceptThread;
    try {
        acceptThread = std::thread([&] {
            success = network.RunAcceptLoop();
            finished.store(true);
        });
    }
    catch (const std::system_error& error) {
        std::cerr << "Server worker failed: " << error.what() << '\n';
        return false;
    }

    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    const bool console = GetConsoleMode(input, &mode) != FALSE;
    bool stopRequested = false;
    // 입력 대기 중에도 통신 루프 종료를 확인해 오류 후 무한 대기를 방지.
    while (!finished.load() && !stopRequested) {
        if (console) {
            DWORD count = 0;
            if (!GetNumberOfConsoleInputEvents(input, &count)) stopRequested = true;
            while (count-- > 0 && !stopRequested) {
                INPUT_RECORD event{};
                DWORD read = 0;
                if (!ReadConsoleInputW(input, &event, 1, &read) || read == 0) {
                    stopRequested = true;
                }
                else if (event.EventType == KEY_EVENT && event.Event.KeyEvent.bKeyDown &&
                    event.Event.KeyEvent.wVirtualKeyCode == VK_RETURN) {
                    stopRequested = true;
                }
            }
        }
        else {
            DWORD available = 1;
            if (GetFileType(input) == FILE_TYPE_PIPE &&
                !PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr)) {
                stopRequested = true;
            }
            if (!stopRequested && available != 0) {
                char value = 0;
                DWORD read = 0;
                if (!ReadFile(input, &value, 1, &read, nullptr) || read == 0 ||
                    value == '\r' || value == '\n') stopRequested = true;
            }
        }
        if (!stopRequested && !finished.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    network.StopAccepting();
    acceptThread.join();
    return success;
}

void ServerApp::Shutdown() {
    if (!initialized) { //중복 종료 방지
        return;
    }

    // 스레드 구현 시 네트워크 종료 전에 정리
    network.Shutdown();
    room = RoomState{};
    port = 0;
    initialized = false;
}
