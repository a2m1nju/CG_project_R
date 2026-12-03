#include "ClientNetwork.h"
#include <ws2tcpip.h>
#include <iostream>
#include <cmath>
#include "Global.h"
#include "Logic.h"
#include <utility>
#include <algorithm>

#pragma comment(lib, "Ws2_32.lib")

namespace {
    // 단계와 무관하게 알려진 서버 메시지의 본문 크기부터 검사한다.
    bool ValidServerPacketSize(const std::uint8_t* packet, std::size_t size)
    {
        if ((packet[3] == LobbyWire::Welcome || packet[3] == LobbyWire::QueueState ||
            packet[3] == LobbyWire::ReadyLobbyState || packet[3] == LobbyWire::RoomClose ||
            packet[3] == LobbyWire::Error || packet[3] == Wire::AssignedId) &&
            Wire::ReadRoundId(packet) != 0) return false;
        switch (packet[3]) {
        case Wire::Ping:
        case Wire::Pong:
            return size == Wire::HeartbeatSize && Wire::ReadRoundId(packet) == 0;
        case LobbyWire::Welcome: return size == 20;
        case LobbyWire::QueueState: return size == 17;
        case LobbyWire::ReadyLobbyState: return size >= 18;
        case LobbyWire::RoomClose: return size == 13;
        case LobbyWire::Error: return size == 19;
        case Wire::AssignedId: return size == Wire::AssignedIdSize;
        case Wire::State: return size == Wire::StateSize;
        case Wire::Result: return size == Wire::ResultSize;
        case Wire::RematchState: return size == Wire::RematchStateSize;
        case Wire::WorldBegin: return size == Wire::WorldBeginSize;
        case Wire::WorldLane: return size == Wire::WorldLaneSize;
        case Wire::WorldActor: return size == Wire::WorldActorSize;
        case Wire::WorldEnd: return size == Wire::WorldEndSize;
        case Wire::Start: return size == 19 + 17 * 3;
        case Wire::PlayerStates:
            return size >= 17 && packet[16] <= 3 &&
                size == 17 + Wire::PlayerStateRecordSize * packet[16];
        case Wire::ItemIdentity: return size == Wire::ItemIdentitySize;
        case Wire::ItemBegin: return size == Wire::ItemBeginSize;
        case Wire::ItemEntry: return size == Wire::ItemEntrySize;
        case Wire::ItemEnd: return size == Wire::ItemEndSize;
        case Wire::ItemRemoved: return size == Wire::ItemRemovedSize;
        case Wire::InventoryState: return size == Wire::InventoryStateSize;
        case Wire::ItemEffect: return size == Wire::ItemEffectSize;
        case Wire::BananaPlaced: return size == Wire::BananaPlacedSize;
        case Wire::BananaHit: return size == Wire::BananaHitSize;
        case Wire::ItemSpawned: return size == Wire::ItemSpawnedSize;
        default: return false;
        }
    }
}

bool ClientNetwork::IsStaleRound(std::uint32_t receivedRound) const
{
    if (receivedRound == 0) return false;
    if (cancelledRoundId != 0 &&
        !Wire::Newer(receivedRound, cancelledRoundId)) return true;
    return latestRoundId != 0 && receivedRound != latestRoundId &&
        !Wire::Newer(receivedRound, latestRoundId);
}

bool ClientNetwork::Connect(const char* serverIp, std::uint16_t port) {
    if (winsockInitialized || serverIp == nullptr || port == 0) {
        return false;
    }

    WSADATA wsaData{};
    const int startupError = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (startupError != 0) {
        std::cerr << "WSAStartup failed: " << startupError << '\n';
        return false;
    }
    winsockInitialized = true;

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);

    if (InetPtonA(AF_INET, serverIp, &address.sin_addr) != 1) {
        std::cerr << "Invalid IPv4 address: " << serverIp << '\n';
        Disconnect();
        return false;
    }

    //연결 종료 후에도 사용자가 GAME START로 같은 서버에 재접속 가능
    serverAddress = serverIp;
    serverPort = port;

    serverSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (serverSocket == INVALID_SOCKET) {
        std::cerr << "socket failed: " << WSAGetLastError() << '\n';
        Disconnect();
        return false;
    }

    u_long nonBlocking = 1;
    if (ioctlsocket(serverSocket, FIONBIO, &nonBlocking) == SOCKET_ERROR) {
        std::cerr << "ioctlsocket failed: " << WSAGetLastError() << '\n';
        Disconnect();
        return false;
    }

    connectStartedAt = std::chrono::steady_clock::now();
    const int result = connect(serverSocket, reinterpret_cast<const sockaddr*>(&address),
        sizeof(address));
    if (result == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        if (error != WSAEWOULDBLOCK && error != WSAEINPROGRESS) {
            std::cerr << "connect failed for " << serverIp << ':' << port
                << " (error " << error << ")\n";
            Disconnect("CONNECTION FAILED - PRESS GAME START TO RETRY");
            return false;
        }
        connecting = true;
        lobby.message = "CONNECTING TO SERVER...";
    }
    else {
        connecting = false;
        std::cout << "Connected to " << serverAddress << ':' << serverPort << '\n';
    }
    lastState = std::chrono::steady_clock::now();
    lastPing = lastState;
    pendingPings.clear();
    heartbeatNonce = 0;
    joinPending = false;
    return true;
}

bool ClientNetwork::PollConnecting()
{
    fd_set writable, failed;
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    FD_SET(serverSocket, &writable);
    FD_SET(serverSocket, &failed);
    timeval timeout{};
    const int ready = select(0, nullptr, &writable, &failed, &timeout);
    int error = 0;
    int errorSize = sizeof(error);
    if (ready == SOCKET_ERROR || (ready > 0 &&
        (getsockopt(serverSocket, SOL_SOCKET, SO_ERROR,
            reinterpret_cast<char*>(&error), &errorSize) == SOCKET_ERROR || error != 0))) {
        std::cerr << "connect failed: " << (error != 0 ? error : WSAGetLastError()) << '\n';
        Disconnect("CONNECTION FAILED - PRESS GAME START TO RETRY");
        return true;
    }
    if (ready == 0) {
        if (std::chrono::steady_clock::now() - connectStartedAt >=
            std::chrono::seconds(Wire::ConnectTimeoutSeconds)) {
            Disconnect("CONNECTION TIMED OUT - PRESS GAME START TO RETRY");
            return true;
        }
        return false;
    }
    connecting = false;
    lastState = lastPing = std::chrono::steady_clock::now();
    std::cout << "Connected to " << serverAddress << ':' << serverPort << '\n';
    lobby.message = "CONNECTED";
    if (!pendingJoinNickname.empty()) {
        const auto nickname = std::move(pendingJoinNickname);
        pendingJoinNickname.clear();
        if (!SendJoin(nickname)) return true;
    }
    return false;
}

ClientNetwork* activeClientNetwork = nullptr;

bool ClientNetwork::Flush() {
    while (!sendBuffer.empty()) {
        const int n = send(serverSocket, reinterpret_cast<const char*>(sendBuffer.data()),
                           static_cast<int>(sendBuffer.size()), 0);
        if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) return true;
        if (n <= 0) { Disconnect(); return false; }
        sendBuffer.erase(sendBuffer.begin(), sendBuffer.begin() + n);
    }
    return true;
}
bool ClientNetwork::Queue(const std::uint8_t* p, std::size_t size) {
    if (!IsConnected() || sendBuffer.size() + size > 16384) { Disconnect(); return false; }
    latestRequestSequences[p[3]] = Wire::Read32(p + 4);
    sendBuffer.insert(sendBuffer.end(), p, p + size); return Flush();
}
bool ClientNetwork::RequestJoin(const std::string& nickname)
{
    if (lobby.stage != LobbyStage::Title) {
        return false;
    }
    if (nickname.empty() || nickname.size() > 24) {
        return false;
    }
    for (const unsigned char ch : nickname) {
        if (ch < 32 || ch > 126) {
            return false;
        }
    }
    if (!IsConnected() && !connecting) {
        // 기존 주소로 접속을 시작하고 완료 후 JOIN을 한 번만 전송.
        const auto address = serverAddress;
        if (address.empty() || serverPort == 0 || !Connect(address.c_str(), serverPort)) {
            lobby.message = "CONNECTION FAILED - PRESS GAME START TO RETRY";
            return false;
        }
    }
    if (connecting) {
        pendingJoinNickname = nickname;
        lobby.stage = LobbyStage::Joining;
        lobby.message = "CONNECTING TO SERVER...";
        return true;
    }
    return SendJoin(nickname);
}

bool ClientNetwork::SendJoin(const std::string& nickname)
{
    auto packet = LobbyWire::MakePacket(
        LobbyWire::Join, 1 + nickname.size(), ++sequence);
    packet[12] =
        static_cast<std::uint8_t>(nickname.size());
    for (std::size_t i = 0; i < nickname.size(); ++i) {
        packet[13 + i] =
            static_cast<std::uint8_t>(nickname[i]);
    }
    lobby = LobbyView{};
    myCharacterId = CharacterId::Chicken;
    myAccessories = {};
    savedAccessories.fill({});
    characterSelectionPending = false;
    lobby.stage = LobbyStage::Joining;
    lobby.message = "JOINING...";
    joinRequestedAt = std::chrono::steady_clock::now();
    joinPending = true;
    return Queue(packet.data(), packet.size());
}
bool ClientNetwork::RequestReady(bool ready)
{
    if (!IsConnected() ||
        lobby.stage != LobbyStage::Ready ||
        !lobby.joined ||
        lobby.readyPending ||
        characterSelectionPending ||
        lobby.leaving)
    {
        return false;
    }
    auto packet =
        LobbyWire::MakePacket(LobbyWire::Ready, 5, ++sequence);
    Wire::Write32(packet.data() + 12, lobby.epoch);
    packet[16] = ready ? 1 : 0;
    lobby.readyPending = true;
    requestedReady = ready;
    return Queue(packet.data(), packet.size());
}
bool ClientNetwork::CanRematch() const
{
    return IsConnected() && lobby.stage == LobbyStage::Result &&
        lobby.joined && !lobby.leaving && roundId != 0 &&
        result.roundId == roundId && result.rematchAllowed && !result.roomClosing;
}

bool ClientNetwork::RequestRematchOpen()
{
    if (!CanRematch() || lobby.rematchPromptOpen) {
        return false;
    }
    std::array<std::uint8_t, Wire::HeaderSize> packet{};
    Wire::Header(packet.data(), packet.size(), Wire::RematchOpen, ++sequence, roundId);
    if (!Queue(packet.data(), packet.size())) {
        return false;
    }
    lobby.rematchPromptOpen = true;
    lobby.rematchSubmitted = false;
    // 화면 표시용이며 실제 제한 시간은 서버에서 검사
    rematchDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    std::cout << "[REMATCH OPEN REQUEST] round=" << roundId << '\n';
    return true;
}

int ClientNetwork::GetRematchSecondsLeft() const
{
    if (!lobby.rematchPromptOpen || lobby.rematchSubmitted) {
        return 0;
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        rematchDeadline - std::chrono::steady_clock::now()).count();
    return remaining <= 0 ? 0 : static_cast<int>((remaining + 999) / 1000);
}

bool ClientNetwork::RequestRematch(bool agree)
{
    if (!CanRematch() || !lobby.rematchPromptOpen || lobby.rematchSubmitted) {
        return false;
    }
    std::array<std::uint8_t, Wire::RematchSize> packet{};
    Wire::Header(packet.data(), packet.size(), Wire::Rematch, ++sequence, roundId);
    packet[12] = agree ? 1 : 0;
    if (!Queue(packet.data(), packet.size())) {
        return false;
    }
    lobby.rematchSubmitted = true; //확정 값은 서버 통지로만 갱신
    std::cout << "[REMATCH REQUEST] round=" << roundId << " agree=" << agree << '\n';
    return true;
}

void ClientNetwork::ResetLobby(const char* message)
{
    if (roundId != 0) cancelledRoundId = roundId;
    latestRequestSequences.fill(0);
    joinPending = false;
    const bool keepResult = lobby.stage == LobbyStage::Result && result.roundId != 0;
    ClearWorld(keepResult);
    lobby = LobbyView{};
    lobby.message = message;
    characterSelectionPending = false;
    if (!keepResult) {
        myCharacterId = CharacterId::Chicken;
        myAccessories = {};
    }
    if (keepResult) {
        result.rematchAllowed = false;
        result.roomClosing = true;
        lobby.stage = LobbyStage::Result; //RESULT·STATS를 확인할 때까지 보존
    }
    else {
        result = ResultData{};
        resultAppearances.clear();
    }
}

bool ClientNetwork::GetResultAppearance(std::uint32_t playerId,
    CharacterId& character, AccessoryLoadout& accessories) const
{
    const auto found = std::find_if(resultAppearances.begin(), resultAppearances.end(),
        [playerId](const LobbyMemberView& p) { return p.id == playerId; });
    if (found == resultAppearances.end()) return false;
    character = found->characterId;
    accessories = found->accessories;
    return true;
}

bool ClientNetwork::ConfirmResult()
{
    if (lobby.stage != LobbyStage::Result || !result.roomClosing || lobby.joined) {
        return false;
    }
    result = ResultData{};
    resultAppearances.clear();
    lobby = LobbyView{};
    if (!IsConnected()) {
        myPlayerId = 0;
    }
    return true;
}

bool ClientNetwork::RequestCharacterSelection(CharacterId id)
{
    if (!IsValidCharacterId(static_cast<std::uint8_t>(id))) return false;
    return RequestAppearanceSelection(id, savedAccessories[static_cast<std::size_t>(id)]);
}
bool ClientNetwork::RequestAppearanceSelection(CharacterId id, AccessoryLoadout accessories)
{
    if (!IsConnected() || lobby.stage != LobbyStage::Ready ||
        !lobby.joined || lobby.readyPending || lobby.leaving ||
        IsMyLobbyReady() || characterSelectionPending ||
        !IsValidCharacterId(static_cast<std::uint8_t>(id)) ||
        !CanEquipHead(id, accessories.head) ||
        !CanEquipBack(id, accessories.back) ||
        !CanEquipFace(id, accessories.face))
    {
        return false;
    }
    if (id == myCharacterId && accessories.head == myAccessories.head &&
        accessories.back == myAccessories.back &&
        accessories.face == myAccessories.face) return true;

    auto packet = LobbyWire::MakePacket(
        LobbyWire::CharacterSelection, 8, ++sequence);
    Wire::Write32(packet.data() + 12, lobby.epoch);
    packet[16] = static_cast<std::uint8_t>(id);
    packet[17] = static_cast<std::uint8_t>(accessories.head);
    packet[18] = static_cast<std::uint8_t>(accessories.back);
    packet[19] = static_cast<std::uint8_t>(accessories.face);
    requestedCharacterId = id;
    requestedAccessories = accessories;
    characterSelectionPending = true;
    return Queue(packet.data(), packet.size());
}
bool ClientNetwork::RequestLeave()
{
    if (connecting) {
        Disconnect("CONNECTION CANCELLED");
        return true;
    }
    if (!IsConnected() ||
        lobby.stage == LobbyStage::Title ||
        lobby.leaving)
    {
        return false;
    }
    auto packet =
        LobbyWire::MakePacket(LobbyWire::Leave, 1, ++sequence);
    packet[12] = 0;
    // 서버의 ROOM_CLOSE를 받은 뒤 타이틀로 복귀.
    lobby.leaving = true;
    lobby.message = "LEAVING...";

    return Queue(packet.data(), packet.size());
}
int ClientNetwork::HandleResultPacket(
    const std::uint8_t* p,
    std::size_t size
)
{
    if (p[3] != Wire::Result) {
        return 0;
    }

    if (size != Wire::ResultSize ||
        p[12] > 1 ||
        p[13] != 3)
    {
        return -1;
    }

    const auto receivedRound =
        Wire::ReadRoundId(p);

    if (!lobby.joined ||
        lobby.leaving ||
        receivedRound == 0 ||
        receivedRound != roundId ||
        lobby.stage != LobbyStage::Playing)
    {
        return 1;
    }

    ResultData received{};

    received.roundId = receivedRound;
    received.rematchAllowed = p[12] != 0;
    received.roomClosing =
        !received.rematchAllowed;

    for (std::size_t i = 0;
        i < received.entries.size();
        ++i)
    {
        const auto* data =
            p + 14 + i * Wire::ResultEntrySize;

        auto& entry = received.entries[i];

        entry.playerId = Wire::Read32(data);
        entry.distanceLanes = Wire::Read32(data + 4);
        entry.survivalTicks = Wire::Read32(data + 8);
        entry.itemsUsed = Wire::Read32(data + 12);

        entry.slot = data[16];
        entry.rank = data[17];
        entry.departed = data[18] != 0;

        if (entry.playerId == 0 ||
            entry.slot > 2 ||
            entry.rank < 1 ||
            entry.rank > 3 ||
            data[18] > 1)
        {
            return -1;
        }

        for (std::size_t j = 0; j < i; ++j) {
            const auto& previous =
                received.entries[j];

            if (previous.playerId == entry.playerId ||
                previous.slot == entry.slot)
            {
                return -1;
            }
        }

        if (received.rematchAllowed &&
            entry.departed)
        {
            return -1;
        }
    }

    const bool containsSelf =
        std::any_of(
            received.entries.begin(),
            received.entries.end(),
            [this](const ResultEntry& entry) {
                return entry.playerId == myPlayerId;
            }
        );

    if (!containsSelf) {
        return -1;
    }

    resultAppearances.clear();
    for (const auto& entry : received.entries) {
        LobbyMemberView appearance;
        appearance.id = entry.playerId;
        const auto player = std::find_if(players.begin(), players.end(),
            [&entry](const RemotePlayerView& p) { return p.id == entry.playerId; });
        const auto member = std::find_if(lobby.members.begin(), lobby.members.end(),
            [&entry](const LobbyMemberView& p) { return p.id == entry.playerId; });
        if (player != players.end()) {
            appearance.characterId = player->characterId;
            appearance.accessories = player->accessories;
        } else if (member != lobby.members.end()) {
            appearance.characterId = member->characterId;
            appearance.accessories = member->accessories;
        }
        resultAppearances.push_back(appearance);
    }
    const auto self = std::find_if(players.begin(), players.end(),
        [this](const RemotePlayerView& p) { return p.id == myPlayerId; });
    if (self != players.end() && !self->alive &&
        self->deathReason == Wire::DeathReason::Chase &&
        !localBirdCarry.active && !isGameOver) {
        beginBirdCarry();
    }
    result = received;
    lobby.rematchVotes.fill(RematchVote::UNSET);
    lobby.rematchPromptOpen = false;
    lobby.rematchSubmitted = false;

    lobby.stage = LobbyStage::Result;
    lobby.message = "RESULT";

    pendingInput = 0;
    moveReady = false;

    std::cout
        << "[RESULT RECEIVED] round="
        << result.roundId
        << '\n';

    for (const auto& entry : result.entries) {
        std::cout
            << " player=" << entry.playerId
            << " slot=" << unsigned(entry.slot)
            << " dist=" << entry.distanceLanes
            << " ticks=" << entry.survivalTicks
            << " used=" << entry.itemsUsed
            << " rank=" << unsigned(entry.rank)
            << " departed=" << entry.departed
            << '\n';
    }

    return 1;
}

int ClientNetwork::HandleRematchStatePacket(
    const std::uint8_t* p, std::size_t size)
{
    if (p[3] != Wire::RematchState) {
        return 0; //다른 메시지는 기존 수신 함수에서 처리
    }

    if (size != Wire::RematchStateSize || p[12] != 3) {
        return -1; //FIX의 투표 상태 패킷 형식 검사
    }

    const auto receivedRound = Wire::ReadRoundId(p);

    if (!lobby.joined ||
        lobby.leaving ||
        lobby.stage != LobbyStage::Result ||
        receivedRound == 0 ||
        receivedRound != roundId ||
        receivedRound != result.roundId ||
        !result.rematchAllowed ||
        result.roomClosing)
    {
        return 1; //이전 경기 또는 현재 적용할 수 없는 투표 상태 무시
    }

    std::array<RematchVote, 3> received{};
    std::array<bool, 3> seen{};

    for (std::size_t i = 0; i < received.size(); ++i) {
        const auto* data =
            p + 13 + i * Wire::RematchVoteSize;

        const auto playerId = Wire::Read32(data);
        const auto value = data[4];

        if (playerId == 0 ||
            value > static_cast<std::uint8_t>(
                RematchVote::DISAGREE))
        {
            return -1;
        }

        const auto it = std::find_if(
            result.entries.begin(),
            result.entries.end(),
            [playerId](const ResultEntry& entry) {
                return entry.playerId == playerId;
            });

        if (it == result.entries.end()) {
            return -1; //현재 경기 결과에 없는 참가자 거절
        }

        const auto index = static_cast<std::size_t>(
            it - result.entries.begin());

        if (seen[index]) {
            return -1; //같은 참가자의 중복 투표 항목 거절
        }

        seen[index] = true;
        received[index] = static_cast<RematchVote>(value);
    }

    // 전체 항목 검사 후 결과 참가자 순서에 맞춰 한 번에 적용
    lobby.rematchVotes = received;

    std::cout << "[REMATCH STATE] round="
        << receivedRound << '\n';

    for (std::size_t i = 0; i < received.size(); ++i) {
        std::cout << " player=" << result.entries[i].playerId
            << " vote=" << static_cast<unsigned>(received[i])
            << '\n';
    }

    return 1;
}

int ClientNetwork::HandleLobbyPacket(
    const std::uint8_t* packet,
    std::size_t size)
{
    const auto type = packet[3];
    if (type != LobbyWire::Welcome &&
        type != LobbyWire::QueueState &&
        type != LobbyWire::ReadyLobbyState &&
        type != LobbyWire::RoomClose &&
        type != LobbyWire::Error)
    {
        return 0;
    }
    if (Wire::ReadRoundId(packet) != 0) {
        return -1;
    }
    if (type == LobbyWire::Welcome) {
        if (size != 20) {
            return -1;
        }
        const auto playerId = Wire::Read32(packet + 16);
        if (playerId == 0 ||
            (myPlayerId != 0 && myPlayerId != playerId))
        {
            return -1;
        }
        if (lobby.stage == LobbyStage::Joining) {
            joinPending = false;
            latestRequestSequences[LobbyWire::Join] = 0;
            myPlayerId = playerId;
            lobby.joined = true;

            std::cout << "JOIN accepted. player="
                << myPlayerId << '\n';
        }
        return 1;
    }
    if (type == LobbyWire::QueueState) {
        if (size != 17 || packet[16] != 0) {
            return -1;
        }
        const auto position = LobbyWire::Read16(packet + 12);
        const auto count = LobbyWire::Read16(packet + 14);
        if (count < 1 || count > 3 ||
            position < 1 || position > count)
        {
            return -1;
        }
        if (!lobby.joined ||
            (lobby.stage != LobbyStage::Joining &&
                lobby.stage != LobbyStage::Matching) ||
            lobby.leaving)
        {
            return 1;
        }
        lobby.stage = LobbyStage::Matching;
        lobby.position = position;
        lobby.count = count;
        lobby.members.clear();
        characterSelectionPending = false;
        lobby.message = "WAITING FOR PLAYERS";
        return 1;
    }
    if (type == LobbyWire::ReadyLobbyState) {
        if (size < 18 || packet[16] != 0 || packet[17] != 3) {
            return -1;
        }
        const auto epoch = Wire::Read32(packet + 12);
        std::vector<LobbyMemberView> members;
        std::size_t offset = 18;
        for (int i = 0; i < 3; ++i) {
            if (offset + 11 > size) {
                return -1;
            }
            LobbyMemberView member;
            member.id = Wire::Read32(packet + offset);
            const auto ready = packet[offset + 5];
            const std::size_t nameLength = packet[offset + 6];
            const auto characterId = packet[offset + 7];
            const auto head = static_cast<HeadAccessory>(packet[offset + 8]);
            const auto back = static_cast<BackAccessory>(packet[offset + 9]);
            const auto face = static_cast<FaceAccessory>(packet[offset + 10]);
            if (member.id == 0 ||
                ready > 1 ||
                !IsValidCharacterId(characterId) ||
                !CanEquipHead(static_cast<CharacterId>(characterId), head) ||
                !CanEquipBack(static_cast<CharacterId>(characterId), back) ||
                !CanEquipFace(static_cast<CharacterId>(characterId), face) ||
                nameLength > 24 ||
                offset + 11 + nameLength > size)
            {
                return -1;
            }
            for (const auto& previous : members) {
                if (previous.id == member.id) {
                    return -1;
                }
            }
            member.ready = ready != 0;
            member.characterId = static_cast<CharacterId>(characterId);
            member.accessories = {head, back, face};
            member.nickname.assign(
                reinterpret_cast<const char*>(packet + offset + 11),
                nameLength);

            members.push_back(std::move(member));
            offset += 11 + nameLength;
        }

        if (offset != size) {
            return -1;
        }

        bool containsMe = false;
        bool allReady = true;

        for (const auto& member : members) {
            containsMe = containsMe || member.id == myPlayerId;
            allReady = allReady && member.ready;
        }

        if (!containsMe) {
            return -1;
        }

        if (!lobby.joined ||
            (lobby.stage != LobbyStage::Joining &&
                lobby.stage != LobbyStage::Matching &&
                lobby.stage != LobbyStage::Ready) ||
            lobby.leaving)
        {
            return 1;
        }

        if (epoch == 0) return -1;
        if (latestLobbyEpoch != 0 && epoch != lobby.epoch &&
            !Wire::Newer(epoch, latestLobbyEpoch))
        {
            return 1;
        }

        lobby.stage = LobbyStage::Ready;
        latestLobbyEpoch = epoch;
        lobby.epoch = epoch;
        lobby.count = 3;
        lobby.members = std::move(members);
        for (const auto& member : lobby.members) {
            if (member.id == myPlayerId) {
                if (lobby.readyPending && member.ready == requestedReady) {
                    lobby.readyPending = false;
                    latestRequestSequences[LobbyWire::Ready] = 0;
                }
                myCharacterId = member.characterId;
                myAccessories = member.accessories;
                savedAccessories[static_cast<std::size_t>(myCharacterId)] = myAccessories;
                if (characterSelectionPending &&
                    myCharacterId == requestedCharacterId &&
                    myAccessories.head == requestedAccessories.head &&
                    myAccessories.back == requestedAccessories.back &&
                    myAccessories.face == requestedAccessories.face) {
                    characterSelectionPending = false;
                    latestRequestSequences[LobbyWire::CharacterSelection] = 0;
                }
                break;
            }
        }

        lobby.message = allReady
            ? "ALL READY - WAITING FOR INIT"
            : "WAITING FOR READY";

        return 1;
    }

    if (type == LobbyWire::RoomClose) {
        if (size != 13) {
            return -1;
        }
        const auto reason = packet[12];
        serverShutdownReceived = reason == LobbyWire::CloseServerShutdown;
        ResetLobby(serverShutdownReceived ? "SERVER SHUT DOWN"
            : reason == LobbyWire::CloseTimeout ? "REMATCH RESPONSE TIMED OUT"
            : reason == LobbyWire::CloseCancelLoading ? "LOADING CANCELLED" : "ROOM CLOSED");

        return 1;
    }

    // 오류 응답
    if (size != 19) {
        return -1;
    }

    const auto code = LobbyWire::Read16(packet + 12);
    const auto rejectedType = packet[14];
    const auto rejectedSequence = Wire::Read32(packet + 15);
    if (rejectedSequence == 0 ||
        latestRequestSequences[rejectedType] != rejectedSequence) {
        return 1; // 이전 요청의 오류가 현재 요청의 대기 상태를 해제하지 않음.
    }
    latestRequestSequences[rejectedType] = 0;

    if (rejectedType == LobbyWire::Join &&
        lobby.stage == LobbyStage::Joining && !lobby.joined) {
        joinPending = false;
        lobby = LobbyView{};
    }

    if (rejectedType == LobbyWire::Ready) lobby.readyPending = false;
    if (rejectedType == LobbyWire::CharacterSelection) characterSelectionPending = false;
    if (rejectedType == LobbyWire::Leave) lobby.leaving = false;
    if (rejectedType == 9) { pendingInput = 0; moveReady = false; }

    if (code == LobbyWire::Busy) {
        lobby.message = "ROOM IS FULL OR UNAVAILABLE";
    }
    else if (code == LobbyWire::Full) {
        lobby.message = "ROOM IS FULL";
    }
    else if (code == LobbyWire::InProgress) {
        lobby.message = "MATCH IS ALREADY IN PROGRESS";
    }
    else if (code == LobbyWire::Duplicate) {
        lobby.message = "ALREADY JOINED";
    }
    else if (code == LobbyWire::Stale) {
        lobby.message = "OLD REQUEST REJECTED";
    }
    else {
        lobby.message = "REQUEST NOT ALLOWED IN THIS PHASE";
    }

    return 1;
}
bool ClientNetwork::PollDisconnected() {
    if (connecting) {
        if (PollConnecting()) return true;
        if (connecting) return false;
    }
    if (!IsConnected()) return false;
    const auto now = std::chrono::steady_clock::now();
    if (!pollingStarted) { lastState = now; pollingStarted = true; }
    const auto timedOut = [&]() {
        const char* message = nullptr;
        if (joinPending && now - joinRequestedAt >=
            std::chrono::seconds(Wire::JoinTimeoutSeconds)) {
            message = "JOIN RESPONSE TIMED OUT - PRESS GAME START TO RETRY";
        }
        else if (!pendingPings.empty() && now - pendingPings.front().second >=
            std::chrono::seconds(Wire::HeartbeatTimeoutSeconds)) {
            message = "SERVER HEARTBEAT TIMED OUT";
        }
        else if (pendingInput && now - pendingSince > std::chrono::seconds(5)) {
            message = "MOVE RESPONSE TIMED OUT";
        }
        if (message) {
            std::cerr << message << '\n';
            Disconnect(message);
            return true;
        }
        return false;
    };
    if (timedOut()) return true;
    if (now - lastPing >= std::chrono::seconds(Wire::HeartbeatIntervalSeconds)) {
        if (++heartbeatNonce == 0) ++heartbeatNonce;
        auto ping = LobbyWire::MakePacket(Wire::Ping, 4, ++sequence);
        Wire::Write32(ping.data() + Wire::HeaderSize, heartbeatNonce);
        if (!Queue(ping.data(), ping.size())) return true;
        pendingPings.emplace_back(heartbeatNonce, now);
        lastPing = now;
    }
    if (!Flush()) return true;
    std::uint8_t buffer[4096];
    const int n = recv(serverSocket, reinterpret_cast<char*>(buffer), sizeof(buffer), 0);
    if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) return timedOut();
    if (n <= 0 || receiveBuffer.size() + n > 16384) { Disconnect(); return true; }
    receiveBuffer.insert(receiveBuffer.end(), buffer, buffer + n);
    std::size_t offset = 0;
    while (receiveBuffer.size() - offset >= 2) {
        const auto* p = receiveBuffer.data() + offset;
        const std::size_t size = (std::size_t(p[0]) << 8) | p[1];
        if (size < Wire::HeaderSize || size > Wire::MaxPacketSize) { Disconnect(); return true; }
        if (receiveBuffer.size() - offset < size) break;
        if (p[2] != 1) { Disconnect(); return true; }
        if (!ValidServerPacketSize(p, size)) { Disconnect(); return true; }
        const auto serverSequence = Wire::Read32(p + 4);
        if (!Wire::Newer(serverSequence, lastServerSequence)) {
            offset += size;
            continue;
        }
        lastServerSequence = serverSequence;
        if (IsStaleRound(Wire::ReadRoundId(p))) {
            offset += size;
            continue;
        }
        if (p[3] == Wire::Ping || p[3] == Wire::Pong) {
            if (size != Wire::HeartbeatSize || Wire::ReadRoundId(p) != 0) {
                Disconnect(); return true;
            }
            const auto nonce = Wire::Read32(p + Wire::HeaderSize);
            if (p[3] == Wire::Ping) {
                auto pong = LobbyWire::MakePacket(Wire::Pong, 4, ++sequence);
                Wire::Write32(pong.data() + Wire::HeaderSize, nonce);
                // Queue 실패 시 Disconnect가 수신 버퍼를 지우므로 즉시 반환.
                if (!Queue(pong.data(), pong.size())) return true;
                lastState = now;
            }
            else {
                const auto pending = std::find_if(
                    pendingPings.begin(), pendingPings.end(),
                    [nonce](const auto& ping) { return ping.first == nonce; });
                if (pending != pendingPings.end()) {
                    pendingPings.erase(pendingPings.begin(), pending + 1);
                    lastState = now;
                }
            }
            offset += size;
            continue;
        }
        const int rematchStatus =
            HandleRematchStatePacket(p, size);

        const int resultStatus = rematchStatus != 0
            ? rematchStatus : HandleResultPacket(p, size);

        const int itemResult = resultStatus != 0
            ? resultStatus : HandleItemPacket(p, size);

        const int worldResult = itemResult != 0
            ? itemResult : HandleWorldPacket(p, size);

        const int lobbyResult = worldResult != 0
            ? worldResult  : HandleLobbyPacket(p, size);
        if (lobbyResult < 0) {
            Disconnect();
            return true;
        }
        if (serverShutdownReceived) {
            // 알림 처리 후에는 수신 버퍼를 더 참조하지 않고 연결을 정리.
            Disconnect("SERVER SHUT DOWN");
            return true;
        }

        // 대기방 응답도 서버 수신 시간에 반영.
        lastState = now;

        if (lobbyResult == 0 && p[3] == Wire::AssignedId) {
            // ID 메시지는 정확히 12바이트여야 함
            if (size != Wire::AssignedIdSize) {
                std::cerr << "Invalid assigned ID packet size." << std::endl;
                Disconnect();
                return true;
            }
            // ID 메시지는 공통 헤더 12바이트 + 플레이어 ID 4바이트
            const std::uint32_t receivedId = Wire::Read32(p + Wire::HeaderSize);
            if (receivedId == 0 ||
                (myPlayerId != 0 && myPlayerId != receivedId)) {
                std::cerr << "Invalid assigned player ID."  << std::endl;
                Disconnect();
                return true;
            }
            // 처음 받았을 때만 저장하고 출력
            if (myPlayerId == 0) {
                myPlayerId = receivedId;
                std::cout << "My player ID: "
                    << myPlayerId << std::endl;
            }
        }
        else if (lobbyResult == 0 && p[3] == Wire::State && size == Wire::StateSize) {

            lastState = now;
            const auto round = Wire::ReadRoundId(p);
            // 현재 라운드에서 내가 기다리던 이동 응답인지 확인
            if (round == roundId &&
                pendingInput &&
                Wire::Read32(p + 12) == pendingInput) {
                pendingInput = 0;
                if (p[28] ==
                    static_cast<std::uint8_t>(
                        Wire::MoveStatus::Accepted)) {
                    // 서버가 승인한 목표 좌표
                    moveX = Wire::ReadFloat(p + 20);
                    moveZ = Wire::ReadFloat(p + 24);
                    moveReady =
                        std::isfinite(moveX) &&
                        std::isfinite(moveZ);
                    // 유효한 승인 좌표와 자기 ID가 있을 때만 출력
                    if (moveReady && myPlayerId != 0) {
                        const auto receivedInputSeq =
                            Wire::Read32(p + 12);
                        const auto serverTick =
                            Wire::Read32(p + 16);
                        std::cout
                            << "[MOVE ACCEPTED]"
                            << " id=" << myPlayerId
                            << " inputSeq=" << receivedInputSeq
                            << " tick=" << serverTick
                            << " x=" << moveX
                            << " z=" << moveZ
                            << std::endl;
                    }
                }
            }
        }
        offset += size;
    }
    receiveBuffer.erase(receiveBuffer.begin(), receiveBuffer.begin() + offset);
    return timedOut();
}
void ClientNetwork::SyncVisual(float x, float y, float z)
{
    if (!Ready()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();

    if (lastVisualSent !=
        std::chrono::steady_clock::time_point{} &&
        now - lastVisualSent < std::chrono::milliseconds(30))
    {
        return;
    }
    std::array<std::uint8_t, Wire::VisualPoseSize> packet{};

    Wire::Header(packet.data(), packet.size(), Wire::VisualPose, ++sequence, roundId);
    Wire::WriteFloat(packet.data() + 12, x);
    Wire::WriteFloat(packet.data() + 16, y);
    Wire::WriteFloat(packet.data() + 20, z);

    if (Queue(packet.data(), packet.size())) {
        lastVisualSent = now;
    }
}
void ClientNetwork::SyncWorld(float x, float z, bool alive) {
    if (!Ready() || pendingInput || moveReady) return;
    std::array<std::uint8_t, Wire::PositionSize> p{};
    Wire::Header(p.data(), p.size(), Wire::WorldPosition, ++sequence, roundId);
    Wire::WriteFloat(p.data() + 12, x); Wire::WriteFloat(p.data() + 16, z);
    p[20] = alive ? 1 : 0; Queue(p.data(), p.size());
}
bool ClientNetwork::RequestMove(Direction direction, float x, float z) {
    if (!Ready() || pendingInput || moveReady) return false;
    SyncWorld(x, z, true);
    const auto p = EncodeMovePacket(++sequence, roundId, ++inputSeq, direction);
    pendingInput = inputSeq; pendingSince = std::chrono::steady_clock::now();
    return Queue(p.data(), p.size());
}
bool ClientNetwork::TakeMove(float& x, float& z) {
    if (!moveReady) return false;
    x = moveX; z = moveZ; moveReady = false; return true;
}
void ClientNetwork::ResetRound()
{
    // Online rounds restart only through the rematch vote.
}

void ClientNetwork::Disconnect(const char* message) {
    ResetLobby(message);
    if (lobby.stage != LobbyStage::Result) {
        myPlayerId = 0; //결과 보존 중에는 본인 표시 유지
    }
    receiveBuffer.clear();
    sendBuffer.clear();
    sequence = inputSeq = pendingInput = roundId = 0; pollingStarted = moveReady = false;
    lastServerSequence = latestRoundId = cancelledRoundId = latestLobbyEpoch = 0;
    latestRequestSequences.fill(0);
    pendingPings.clear();
    heartbeatNonce = 0;
    joinPending = false;
    lastPing = joinRequestedAt = {};
    connecting = serverShutdownReceived = false;
    pendingJoinNickname.clear();
    connectStartedAt = {};
    if (serverSocket != INVALID_SOCKET) {
        const auto socket = serverSocket;
        serverSocket = INVALID_SOCKET;
        shutdown(socket, SD_BOTH);
        closesocket(socket);
    }

    if (winsockInitialized) {
        WSACleanup();
        winsockInitialized = false;
    }
}
