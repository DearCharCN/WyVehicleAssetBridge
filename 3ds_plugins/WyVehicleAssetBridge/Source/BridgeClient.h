#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <nlohmann/json.hpp>

struct WyColliderBuildSettings;
struct WyHullCollapseResult
{
    std::size_t replaced = 0;
    std::vector<std::string> errors;
};

struct WyBridgeTask
{
    std::string transferId;
    // onMain is synchronous. The dispatcher checks the scene/lifetime again
    // immediately before executing a queued SDK call on the Max UI thread.
    std::function<nlohmann::json(std::function<nlohmann::json()>)> onMain;
    std::function<void(const wchar_t*)> report;
    std::function<void()> checkpoint;
    std::function<void(std::size_t, std::size_t)> progress;
    std::function<nlohmann::json(std::function<nlohmann::json()>)> writeOnMain;
    std::function<void(int)> waitingForTurn;
    std::function<bool()> waitCancelled;
    std::function<bool()> leaveWaiting;
};

class WyBridgeClient
{
  public:
    WyBridgeClient();
    ~WyBridgeClient();
    WyBridgeClient(const WyBridgeClient&) = delete;
    WyBridgeClient& operator=(const WyBridgeClient&) = delete;
    // Scene operations run serially. The liveness worker only uses the socket
    // between complete request/reply pairs and never calls the Max SDK.
    // The optional handshake notification runs on the main thread before scene comparison.
    using ConnectionChanged = std::function<void(bool, const std::string&)>;
    nlohmann::json Refresh(const WyBridgeTask& task, bool reconnect = false, const ConnectionChanged& onConnection = {},
                           bool quiet = false);
    nlohmann::json Poll(const WyBridgeTask& task, const std::set<std::string>& dirtyIds, bool rescanAll);
    nlohmann::json AfterOperation(const WyBridgeTask& task);
    bool CanPoll() const;
    bool IsConnected() const;
    bool IsPaused() const { return paused_; }
    void PauseConnection();
    void AllowReconnect() { paused_ = false; }
    void SetSessionVehicleName(std::string name);
    std::string OpenSession(const WyBridgeTask& task, bool reconnect);
    // False means the user cancelled while waiting; no work was executed.
    bool RunUserTask(const WyBridgeTask& task, const std::function<void(const WyBridgeTask&)>& work);
    void SetVehicle(const nlohmann::json& vehicle, const WyBridgeTask& task);
    void Sync(const std::vector<std::string>& ids, bool toUE, const WyBridgeTask& task, bool firstCreate = false);
    void BuildCollider(const WyColliderBuildSettings& settings, const WyBridgeTask& task);
    WyHullCollapseResult CollapseSelectedMeshes(const nlohmann::json& selection, const WyBridgeTask& task);
    void Interrupt();

  private:
    void Connect(const WyBridgeTask& task);
    void CloseSocket(bool pauseOnLoss);
    void MonitorConnection();
    nlohmann::json HelloRequest();
    void TransferFrame(std::string& bytes, const WyBridgeTask& task, bool guardLocalSource = false);
    nlohmann::json Request(nlohmann::json request, const WyBridgeTask& task, bool guardLocalSource = false);
    void SyncSelected(const std::vector<std::string>& ids, bool toUE, const WyBridgeTask& task);
    void MergeRemote(const nlohmann::json& reply, std::set<std::string>& dirty);
    void Recompare(nlohmann::json& scene, const std::set<std::string>& ids, const WyBridgeTask& task);
    bool LocalMatches(const std::string& id, const nlohmann::json* item) const;
    nlohmann::json CachedView(const WyBridgeTask& task) const;
    // ioMutex_ owns an entire exchange. socketMutex_ permits an asynchronous
    // shutdown without closing a socket while its handle is being used.
    std::mutex ioMutex_;
    std::mutex socketMutex_;
    std::uintptr_t socket_ = ~std::uintptr_t(0);
    std::atomic<bool> online_{false}, paused_{false};
    bool heartbeatSupported_ = false;
    unsigned heartbeatIntervalMs_ = 3000, heartbeatTimeoutMs_ = 15000;
    unsigned long long lastPing_ = 0;
    std::mutex monitorMutex_;
    std::condition_variable monitorWake_;
    std::string sessionVehicleName_, advertisedName_;
    bool stopping_ = false;
    std::thread monitor_;
    bool winsock_ = false;
    // Keep lightweight outline records and compact UE payloads. The latter let a
    // local-only edit compare against the last UE version without a network read.
    std::map<std::string, std::array<unsigned char, 32>> localVersions_;
    std::map<std::string, std::string> remoteVersions_;
    nlohmann::json vehicle_, hello_;
    nlohmann::json localHeaders_, remoteHeaders_, localNodes_, baseView_;
    std::map<std::string, std::vector<std::uint8_t>> remoteData_;
    std::map<std::string, std::string> statuses_;
    std::set<std::string> afterDirty_;
    std::set<std::string> verifyRemote_;
    bool pendingRescan_ = false;
    bool retryQuietRefresh_ = false;
    std::string cursor_;
    bool compared_ = false;
};
