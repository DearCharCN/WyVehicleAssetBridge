#include <winsock2.h>
#include <mstcpip.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#include "BridgeClient.h"
#include "BridgeCompare.h"
#include "MaxScene.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <chrono>
#include <filesystem>
#include <map>
#include <limits>
#include <set>
#include <stdexcept>
#include <thread>

namespace
{
using Json = nlohmann::json;
constexpr uint32_t MaxFrame = 256u * 1024u * 1024u;
using Index = std::map<std::string, const Json*>;
constexpr char Collider[] = "BodyCollider";
constexpr char HullPrefix[] = "BodyCollider/";
bool IsHull(const std::string& id) { return id.starts_with(HullPrefix); }

struct HullNameLess
{
    bool operator()(const std::string& a, const std::string& b) const
    {
        const std::filesystem::path left(std::u8string(a.begin(), a.end())), right(std::u8string(b.begin(), b.end()));
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};
bool HasNamedHulls(const Json& parent, bool remote)
{
    if (parent.value("hullIdentityUncertain", false) || parent.value("unmatched", false) || parent.contains("error") ||
        !parent.contains("data") || !parent.at("data").contains("shapes") || (remote && !parent.contains("hullRevisions")))
        return false;
    std::set<std::string, HullNameLess> names{"None"};
    for (const auto& shape : parent.at("data").at("shapes"))
    {
        const auto& name = shape.at("name").get_ref<const std::string&>();
        if (name.empty() || !names.insert(name).second || (remote && !parent.at("hullRevisions").contains(name)))
            return false;
    }
    return true;
}
Json HullItem(const Json& parent, const Json& shape)
{
    const auto& name = shape.at("name").get_ref<const std::string&>();
    Json item = {{"id", HullPrefix + name}, {"name", name}, {"kind", "physicsHull"}, {"lod", 0}, {"data", shape}};
    if (parent.contains("asset")) item["asset"] = parent.at("asset");
    if (parent.contains("hullRevisions")) item["revision"] = parent.at("hullRevisions").at(name);
    return item;
}
void ExpandHullItems(Json& items, bool remote)
{
    Json children = Json::array();
    for (const auto& item : items)
        if (item.at("id") == Collider && HasNamedHulls(item, remote))
            for (const auto& shape : item.at("data").at("shapes"))
                children.push_back(HullItem(item, shape));
    for (auto& child : children) items.push_back(std::move(child));
}
std::array<unsigned char, 32> LocalVersion(const Json& item)
{
    auto bytes = Json::to_cbor(item);
    std::array<unsigned char, 32> digest{};
    if (bytes.size() > std::numeric_limits<ULONG>::max() ||
        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes.data(), static_cast<ULONG>(bytes.size()), digest.data(),
                   static_cast<ULONG>(digest.size())) < 0)
        throw std::runtime_error("计算 Max 节点快照失败。");
    return digest;
}
Index ById(const Json& items)
{
    Index result;
    for (const auto& item : items)
    {
        auto id = item.at("id").get<std::string>();
        if (!result.emplace(id, &item).second)
            throw std::runtime_error("存在重复作用域：" + id);
    }
    return result;
}
const Json* Lookup(const Index& items, const std::string& id)
{
    auto it = items.find(id);
    return it == items.end() ? nullptr : it->second;
}
std::string PartName(const std::string& name)
{
    const auto separator = name.find('_');
    return separator == std::string::npos ? name : name.substr(separator + 1);
}
const Json* ScopeForComparison(const Index& remote, const std::string& id, const Json* local)
{
    if (const auto* exact = Lookup(remote, id))
        return exact;
    if (local && local->at("kind") == "skeletalPart")
        return Lookup(remote, "LOD" + std::to_string(local->at("lod").get<int>()) + "_Unmapped");
    if (local && local->at("kind") == "staticMesh")
        if (const auto* baseLod = Lookup(remote, "LOD0_" + PartName(id)); baseLod && baseLod->value("assetConflict", false))
            return baseLod;
    return nullptr;
}
bool HasFields(const Json& fields)
{
    return !fields.value("type", "").empty() && !fields.value("name", "").empty() && !fields.value("variant", "").empty();
}
Json Header(const Json& item, bool previews = false)
{
    Json out = Json::object();
    for (auto it = item.begin(); it != item.end(); ++it)
        if (it.key() != "data")
            out[it.key()] = it.value();
    if (item.contains("data"))
    {
        out["data"] = Json::object();
        if (previews)
            for (auto field : {"bones", "shapes"})
                if (item.at("data").contains(field))
                {
                    out["data"][field] = Json::array();
                    for (const auto& member : item.at("data").at(field))
                        out["data"][field].push_back({{"name", member.at("name")}, {"parent", member.value("parent", "")}});
                }
    }
    return out;
}
void CheckFields(const Json& fields)
{
    if (!HasFields(fields))
        throw std::runtime_error("请填写载具类型、载具名和变体名。");
    for (auto key : {"type", "name", "variant"})
    {
        const auto& text = fields.at(key).get_ref<const std::string&>();
        if (text.size() > 384 || text.find_first_of("\\/.:*?\"<>|,;'&!~@#(){}[]=^%$\x60 \t\r\n") != std::string::npos)
            throw std::runtime_error("载具字段包含 UE 路径不支持的字符。");
    }
}
std::string Asset(const Json& fields, const std::string& kind, const std::string& part, const Json* remote)
{
    if (!HasFields(fields) || (remote && remote->value("assetConflict", false)))
        return {};
    if (remote)
    {
        const auto package = remote->value("asset", "");
        if (package.starts_with("/Game/"))
            return "Content" + package.substr(5) + ".uasset";
    }
    const auto name = fields.at("name").get<std::string>(), variant = fields.at("variant").get<std::string>();
    auto base = "Content/Vehicle/" + fields.at("type").get<std::string>() + "/" + name + "/" + name + "_" + variant + "/";
    if (kind == "skeleton")
    {
        const auto suffix = variant == "Base" ? name : name + "_" + variant;
        return base + "Skeleton/SKEL_" + suffix + ".uasset";
    }
    if (kind == "physics" || kind == "physicsHull")
        return base + "PhysicsAsset/PHYS_" + name + "_Body.uasset";
    if (kind == "skeletalPart")
        return base + "SkeletalMesh/SK_" + name + ".uasset";
    return base + "StaticMesh/SM_" + part + ".uasset";
}
std::string Compare(const Json* local, const Json* remote, bool online, const std::string& vehicleName)
{
    if (!online)
        return "offline";
    if ((remote && (remote->value("unmatched", false) || remote->contains("error") || !remote->contains("data"))) ||
        (local && (local->value("unmatched", false) || local->contains("error") || !local->contains("data"))))
        return "unmatched";
    if (!remote)
        return "ueMissing";
    if (!local)
        return "maxMissing";
    return WySameScope(*local, *remote, vehicleName) ? "equal" : "different";
}
void CheckMaterialSupport(const Json* local, const Json& hello, bool toUE)
{
    if (!local || !local->contains("data") || !local->at("data").contains("materialSlots"))
        return;
    const auto& slots = local->at("data").at("materialSlots");
    if (!slots.empty() && !hello.value("meshMaterialSlots", false))
        throw std::runtime_error("当前 UE 插件不支持材质槽同步，请更新 UE 插件后重新连接。");
    if (toUE && !hello.value("vehicleMaterialNames", false) &&
        std::any_of(slots.begin(), slots.end(), [](const Json& slot) { return slot.at("name").get_ref<const std::string&>().starts_with("MI_"); }))
        throw std::runtime_error("当前 UE 插件不支持按车名创建材质实例，请更新 UE 插件后重新连接。");
}
struct OutlineScope
{
    std::string id, kind, part, status, asset, error;
    int lod;
    const Json* localNodes;
    const Json* remoteItem;
};
using ScopeList = std::vector<const OutlineScope*>;

Json Row(const std::string& id, const std::string& parent, const std::string& name, const std::string& kind,
         const std::string& theme)
{
    return {{"id", id}, {"parent", parent}, {"name", name}, {"owner", id}, {"kind", kind}, {"theme", theme},
            {"status", "none"}, {"asset", ""}, {"canToUE", false}, {"canToMax", false}, {"scopes", Json::array()},
            {"maxNode", nullptr}};
}

// Scope IDs remain protocol IDs. Groups include all their descendants even while
// a search/filter hides rows; each receiving direction is resolved against the leaf status.
Json ActionRow(const std::string& id, const std::string& parent, const std::string& name, const std::string& kind,
               const std::string& theme, const ScopeList& scopes)
{
    Json row = Row(id, parent, name, kind, theme);
    if (scopes.empty())
        return row;
    const auto& first = *scopes.front();
    bool toUE = false, toMax = false, mixed = false, sharedAsset = true;
    for (const auto* scope : scopes)
    {
        row["scopes"].push_back(scope->id);
        toUE |= scope->status == "different" || scope->status == "ueMissing";
        toMax |= scope->status == "different" || scope->status == "maxMissing";
        mixed |= scope->status != first.status;
        sharedAsset &= scope->asset == first.asset;
    }
    row["canToUE"] = toUE;
    row["canToMax"] = toMax;
    row["status"] = mixed ? (toUE || toMax ? "different" : "unmatched") : first.status;
    if (sharedAsset)
        row["asset"] = first.asset;
    if (scopes.size() == 1 && !first.error.empty())
        row["error"] = first.error;
    return row;
}

void AddPreviews(Json& rows, const OutlineScope& scope, const std::string& category)
{
    const bool skeleton = scope.kind == "skeleton";
    const std::string kind = skeleton ? "bone" : "hull", owner = skeleton ? category : scope.id;
    auto append = [&](const std::string& id, const std::string& parent, const std::string& name, const Json* key)
    {
        auto row = Row(id, parent, name, kind, scope.kind);
        row["owner"] = owner;
        row["asset"] = scope.asset;
        if (key)
            row["maxNode"] = *key;
        rows.push_back(std::move(row));
    };
    const Json* localRoot = scope.localNodes ? &scope.localNodes->front() : nullptr;
    if (skeleton)
        append("Root", category, "Root", localRoot);

    // Max permits duplicate display names. Parent handles, not names, preserve
    // that hierarchy and keep each scene selection unambiguous even for invalid rigs.
    std::map<unsigned long, std::string> byHandle;
    std::map<std::string, std::string> byName;
    if (skeleton)
        byName.emplace("Root", scope.id);
    if (localRoot)
    {
        byHandle.emplace(localRoot->at("handle").get<unsigned long>(), scope.id);
        for (size_t i = 1; i < scope.localNodes->size(); ++i)
        {
            const Json& key = scope.localNodes->at(i);
            auto handle = key.at("handle").get<unsigned long>();
            const auto id = kind + ":node:" + std::to_string(handle);
            const auto& name = key.at("name").get_ref<const std::string&>();
            append(id, byHandle.at(key.at("parent").get<unsigned long>()), name, &key);
            byHandle.emplace(handle, id);
            byName.emplace(name, id);
        }
    }
    if (!scope.remoteItem || !scope.remoteItem->contains("data"))
        return;
    const Json& data = scope.remoteItem->at("data");
    auto members = data.find(skeleton ? "bones" : "shapes");
    if (members == data.end() || !members->is_array())
        return;
    for (const auto& member : *members)
    {
        const auto& name = member.at("name").get_ref<const std::string&>();
        if (byName.contains(name))
            continue;
        const auto id = kind + ":remote:" + name;
        const auto parent = byName.find(member.value("parent", ""));
        append(id, parent != byName.end() ? parent->second : scope.id, name, nullptr);
        byName.emplace(name, id);
    }
}
void AddMeshGroups(Json& rows, const std::string& group, const std::string& title, const std::string& theme,
                   const ScopeList& scopes)
{
    rows.push_back(ActionRow(group, "", title, "category", theme, scopes));
    std::map<std::string, ScopeList> parts;
    for (const auto* scope : scopes)
        parts[scope->part].push_back(scope);
    for (auto& [name, lods] : parts)
    {
        std::stable_sort(lods.begin(), lods.end(), [](const auto* a, const auto* b) { return a->lod < b->lod; });
        const auto partId = "part:" + theme + ":" + name;
        rows.push_back(ActionRow(partId, group, name, "part", theme, lods));
        for (const auto* lod : lods)
        {
            auto row = ActionRow(lod->id, partId, "LOD" + std::to_string(lod->lod), theme, theme, {lod});
            if (lod->localNodes)
                row["maxNode"] = lod->localNodes->front();
            rows.push_back(std::move(row));
        }
    }
}
void AddHullRows(Json& rows, const OutlineScope& parent, const ScopeList& children)
{
    std::map<std::string, const OutlineScope*> named;
    for (const auto* child : children) named.emplace(child->id, child);
    auto append = [&](const OutlineScope& scope, const std::string& parentId, const Json* key)
    {
        auto row = ActionRow(scope.id, parentId, scope.id.substr(sizeof(HullPrefix) - 1), "physicsHull", "physics", {&scope});
        if (key) row["maxNode"] = *key;
        rows.push_back(std::move(row));
    };
    if (parent.localNodes)
    {
        std::map<unsigned long, std::string> parents{{parent.localNodes->front().at("handle").get<unsigned long>(), parent.id}};
        for (size_t i = 1; i < parent.localNodes->size(); ++i)
        {
            const Json& node = parent.localNodes->at(i);
            const auto& name = node.at("name").get_ref<const std::string&>();
            const auto handle = node.at("handle").get<unsigned long>();
            const auto parentId = parents.at(node.at("parent").get<unsigned long>());
            auto it = named.find(HullPrefix + name);
            if (it != named.end())
            {
                append(*it->second, parentId, &node);
                parents.emplace(handle, it->first);
                named.erase(it);
            }
            else
            {
                auto id = "hull:node:" + std::to_string(handle);
                auto row = Row(id, parentId, name, "hull", "physics");
                row["owner"] = parent.id;
                row["asset"] = parent.asset;
                row["maxNode"] = node;
                rows.push_back(std::move(row));
                parents.emplace(handle, std::move(id));
            }
        }
    }
    for (const auto& [id, child] : named) append(*child, parent.id, nullptr);
}
Json Outline(const Json& vehicle, const Json& localItems, const Json& remoteItems, const Json& localNodes,
             bool online, bool hullItemSync, const WyBridgeTask& task, const std::map<std::string, std::string>* known = nullptr,
             std::map<std::string, std::string>* measured = nullptr)
{
    auto local = ById(localItems), remote = ById(remoteItems);
    // A Max-only LOD still belongs to the UE asset used by the other LODs, including older unprefixed assets.
    Index remoteStaticParts;
    for (const auto& [id, item] : remote)
        if (item->at("kind") == "staticMesh" && item->contains("asset"))
            remoteStaticParts.try_emplace(PartName(id), item);
    Index all = remote;
    for (auto& [id, item] : local)
        all[id] = item;
    std::set<std::string> ambiguousHulls;
    std::map<std::string, std::string, HullNameLess> spellings;
    for (const auto& [id, item] : all)
        if (IsHull(id))
        {
            auto [it, inserted] = spellings.emplace(id, id);
            if (!inserted && it->second != id)
            {
                ambiguousHulls.insert(id);
                ambiguousHulls.insert(it->second);
            }
        }
    task.report(L"正在比对节点并生成资源大纲…");
    std::vector<OutlineScope> scopes;
    scopes.reserve(all.size());
    const auto vehicleName = vehicle.value("name", "");
    for (const auto& [id, item] : all)
    {
        task.checkpoint();
        task.progress(scopes.size(), all.size());
        const auto* localItem = Lookup(local, id);
        const auto* remoteItem = ScopeForComparison(remote, id, localItem);
        auto kind = item->at("kind").get<std::string>();
        auto part = PartName(item->value("name", id));
        const auto* assetItem = kind == "staticMesh" && !remoteItem ? Lookup(remoteStaticParts, part) : remoteItem;
        auto asset = Asset(vehicle, kind, part, assetItem);
        const auto keys = localNodes.find(id);
        auto error = item->contains("error") ? item->at("error").get<std::string>() :
                           remoteItem ? remoteItem->value("reason", remoteItem->value("error", "")) : "";
        std::string status;
        if (known && online && localItem && Lookup(remote, id))
            status = known->contains(id) ? known->at(id) : "unmatched";
        else
            status = Compare(localItem, remoteItem, online, vehicleName);
        if (ambiguousHulls.contains(id))
        {
            status = "unmatched";
            error = "两端凸包名仅大小写不同，请统一名称后重新比对。";
        }
        if (measured)
            (*measured)[id] = status;
        scopes.push_back({id, std::move(kind), std::move(part), std::move(status),
                          std::move(asset), error, item->value("lod", 0),
                          keys != localNodes.end() && !keys->empty() ? &*keys : nullptr, Lookup(remote, id)});
    }
    std::map<std::string, ScopeList> kinds;
    for (const auto& scope : scopes)
        kinds[scope.kind].push_back(&scope);
    Json rows = Json::array();
    const auto& skeletons = kinds["skeleton"];
    rows.push_back(ActionRow("group:skeleton", "", "骨骼", "category", "skeleton", skeletons));
    for (const auto* skeleton : skeletons)
        AddPreviews(rows, *skeleton, "group:skeleton");
    AddMeshGroups(rows, "group:skeletal", "骨骼网格体", "skeletalPart", kinds["skeletalPart"]);
    AddMeshGroups(rows, "group:static", "静态网格体", "staticMesh", kinds["staticMesh"]);
    const auto& collisions = kinds["physics"];
    rows.push_back(ActionRow("group:physics", "", "碰撞体", "category", "physics", collisions));
    for (const auto* collision : collisions)
    {
        rows.push_back(ActionRow(collision->id, "group:physics", collision->id, "physics", "physics", {collision}));
        const auto* left = Lookup(local, collision->id);
        const auto* right = Lookup(remote, collision->id);
        if (hullItemSync && (!left || HasNamedHulls(*left, false)) && (!right || HasNamedHulls(*right, true)))
            AddHullRows(rows, *collision, kinds["physicsHull"]);
        else
            AddPreviews(rows, *collision, "group:physics");
    }
    if (!all.empty())
        task.progress(all.size(), all.size());
    return rows;
}
void Transfer(SOCKET sock, char* data, size_t length, bool writing, const WyBridgeTask& task)
{
    while (length)
    {
        task.checkpoint();
        const int count = static_cast<int>((std::min)(length, size_t(1024 * 1024)));
        const int n = writing ? send(sock, data, count, 0) : recv(sock, data, count, 0);
        if (n <= 0)
            throw std::runtime_error("与 UE 的连接已中断或超时，请重新比对后再操作。");
        data += n;
        length -= n;
    }
}
Json DecodeReply(const std::string& bytes)
{
    auto reply = Json::parse(bytes);
    if (!reply.value("ok", false))
        throw std::runtime_error(reply.value("error", "UE 操作失败。"));
    return reply;
}
} // namespace

WyBridgeClient::WyBridgeClient()
{
    WSADATA data{};
    winsock_ = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    if (winsock_)
        monitor_ = std::thread(&WyBridgeClient::MonitorConnection, this);
}
WyBridgeClient::~WyBridgeClient()
{
    PauseConnection();
    {
        std::lock_guard lock(monitorMutex_);
        stopping_ = true;
    }
    monitorWake_.notify_all();
    if (monitor_.joinable())
        monitor_.join();
    CloseSocket(false);
    if (winsock_)
        WSACleanup();
}
void WyBridgeClient::CloseSocket(bool pauseOnLoss)
{
    std::lock_guard lock(socketMutex_);
    if (online_ && pauseOnLoss)
        paused_ = true;
    online_ = false;
    if (socket_ != INVALID_SOCKET)
        closesocket(socket_);
    socket_ = INVALID_SOCKET;
}
void WyBridgeClient::Interrupt()
{
    std::lock_guard lock(socketMutex_);
    online_ = false;
    if (socket_ != INVALID_SOCKET)
        shutdown(socket_, SD_BOTH);
}
void WyBridgeClient::PauseConnection()
{
    paused_ = true;
    Interrupt();
    std::unique_lock io(ioMutex_, std::try_to_lock);
    if (io.owns_lock())
        CloseSocket(false);
    monitorWake_.notify_one();
}

void WyBridgeClient::SetSessionVehicleName(std::string name)
{
    {
        std::lock_guard lock(monitorMutex_);
        if (sessionVehicleName_ == name)
            return;
        sessionVehicleName_ = std::move(name);
    }
    monitorWake_.notify_one();
}
Json WyBridgeClient::HelloRequest()
{
    std::lock_guard lock(monitorMutex_);
    return {{"op", "hello"}, {"maxPid", GetCurrentProcessId()}, {"vehicleName", sessionVehicleName_}};
}
void WyBridgeClient::Connect(const WyBridgeTask& task)
{
    std::lock_guard io(ioMutex_);
    task.checkpoint();
    if (IsPaused())
        throw std::runtime_error("UE 已断开，请点击重新连接。");
    if (IsConnected())
        return;
    CloseSocket(false);
    if (!winsock_)
        throw std::runtime_error("Windows TCP 初始化失败。");
    int port = 51976;
    wchar_t portText[12]{};
    DWORD n = GetEnvironmentVariableW(L"WY_VEHICLE_BRIDGE_PORT", portText, 12);
    if (n > 0 && n < 12)
    {
        port = _wtoi(portText);
        if (port < 1 || port > 65535)
            throw std::runtime_error("桥接端口无效。");
    }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        throw std::runtime_error("无法创建 TCP 套接字。");
    {
        std::lock_guard lock(socketMutex_);
        socket_ = s;
    }
    try
    {
        task.checkpoint();
        u_long nonblocking = 1;
        ioctlsocket(s, FIONBIO, &nonblocking);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(port));
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
        {
            fd_set writable, failed;
            FD_ZERO(&writable);
            FD_ZERO(&failed);
            FD_SET(s, &writable);
            FD_SET(s, &failed);
            timeval deadline{1, 0};
            int err = 0, slen = sizeof(err);
            if (WSAGetLastError() != WSAEWOULDBLOCK || select(0, nullptr, &writable, &failed, &deadline) <= 0 ||
                getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &slen) == SOCKET_ERROR || err)
                throw std::runtime_error("UE 未连接，请打开已启用载具桥接插件的望月工程。");
        }
        nonblocking = 0;
        ioctlsocket(s, FIONBIO, &nonblocking);
        DWORD timeout = 60000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&timeout), sizeof(timeout));
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char*>(&timeout), sizeof(timeout));
        // TCP keepalive also covers a long in-flight UE build, while application
        // heartbeats use the same request stream during idle/local work.
        tcp_keepalive keepalive{1, 10000, 3000};
        DWORD unused = 0;
        WSAIoctl(s, SIO_KEEPALIVE_VALS, &keepalive, sizeof(keepalive), nullptr, 0, &unused, nullptr, nullptr);
        auto hello = HelloRequest();
        auto bytes = hello.dump();
        TransferFrame(bytes, task);
        hello_ = DecodeReply(bytes);
        if (hello_.value("service", "") != "WyVehicleAssetBridge" || hello_.value("protocol", 0) != 1)
            throw std::runtime_error("UE 插件协议版本不匹配。");
        heartbeatSupported_ = hello_.value("multiClient", false);
        if (heartbeatSupported_)
        {
            // A valid editor job can take minutes. TCP keepalive plus shutdown
            // wake the current request if the peer or transport disappears.
            timeout = 0;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&timeout), sizeof(timeout));
        }
        heartbeatIntervalMs_ = 1000 * std::clamp(hello_.value("heartbeatSeconds", 3), 1, 60);
        heartbeatTimeoutMs_ = 1000 * std::clamp(hello_.value("heartbeatTimeoutSeconds", 15), 2, 120);
        lastPing_ = GetTickCount64();
        advertisedName_ = hello.at("vehicleName").get<std::string>();
        {
            std::lock_guard lock(socketMutex_);
            task.checkpoint();
            if (paused_)
                throw std::runtime_error("连接已取消。");
            online_ = true;
        }
        monitorWake_.notify_one();
    }
    catch (...)
    {
        CloseSocket(false);
        throw;
    }
}
nlohmann::json WyBridgeClient::Request(Json request, const WyBridgeTask& task, bool guardLocalSource)
{
    task.checkpoint();
    if (!task.transferId.empty())
        request["taskId"] = task.transferId;
    // Let heartbeats run while a large job encodes or decodes its payload.
    auto bytes = request.dump();
    {
        std::lock_guard io(ioMutex_);
        if (!IsConnected())
            throw std::runtime_error("请先连接 UE。");
        TransferFrame(bytes, task, guardLocalSource);
    }
    task.checkpoint();
    return DecodeReply(bytes);
}
void WyBridgeClient::TransferFrame(std::string& bytes, const WyBridgeTask& task, bool guardLocalSource)
{
    task.checkpoint();
    if (socket_ == INVALID_SOCKET)
        throw std::runtime_error("请先连接 UE。");
    if (bytes.size() > MaxFrame)
        throw std::runtime_error("单次数据超过传输上限。");
    uint32_t length = htonl(static_cast<uint32_t>(bytes.size()));
    try
    {
        Transfer(socket_, reinterpret_cast<char*>(&length), 4, true, task);
        if (guardLocalSource)
        {
            // UE cannot dispatch an incomplete frame. Recheck Max after the large upload,
            // immediately before sending the final byte that allows UE to apply the edit.
            Transfer(socket_, bytes.data(), bytes.size() - 1, true, task);
            task.onMain([] { return Json(nullptr); });
            Transfer(socket_, &bytes.back(), 1, true, task);
        }
        else
            Transfer(socket_, bytes.data(), bytes.size(), true, task);
        Transfer(socket_, reinterpret_cast<char*>(&length), 4, false, task);
        length = ntohl(length);
        if (!length || length > MaxFrame)
            throw std::runtime_error("UE 响应帧长度无效。");
        bytes.resize(length);
        Transfer(socket_, bytes.data(), bytes.size(), false, task);
        task.checkpoint();
    }
    catch (...)
    {
        CloseSocket(true);
        throw;
    }
}
Json WyBridgeClient::Refresh(const WyBridgeTask& task, bool reconnect, const ConnectionChanged& onConnection, bool quiet)
{
    task.checkpoint();
    task.report(L"正在连接 UE…");
    if (reconnect)
    {
        std::lock_guard io(ioMutex_);
        CloseSocket(false);
    }
    compared_ = false;
    Json view = {{"connected", false},
                 {"error", ""},
                 {"project", ""},
                 {"types", Json::array()},
                 {"empty", false},
                 {"rows", Json::array()},
                 {"vehicle", {{"type", ""}, {"name", ""}, {"variant", "Base"}}}};
    Json scene = {{"items", Json::array()}, {"outlineNodes", Json::object()}}, remote = Json::array();
    localVersions_.clear();
    remoteVersions_.clear();
    remoteData_.clear();
    localHeaders_ = remoteHeaders_ = localNodes_ = Json::object();
    baseView_ = nullptr;
    statuses_.clear();
    cursor_.clear();
    afterDirty_.clear();
    verifyRemote_.clear();
    pendingRescan_ = false;
    retryQuietRefresh_ = false;
    try
    {
        if (IsConnected())
            hello_ = Request(HelloRequest(), task);
        else
            Connect(task);
        view["connected"] = true;
        view["project"] = hello_.at("project");
        view["types"] = hello_.at("types");
    }
    catch (const std::exception& e)
    {
        task.checkpoint();
        view["error"] = e.what();
    }
    if (onConnection)
        task.onMain([&]
        {
            onConnection(view.at("connected").get<bool>(), view.at("project").get<std::string>());
            return Json(nullptr);
        });
    try
    {
        task.report(L"正在读取 Max 场景…");
        scene = WyReadScene(task.onMain, true);
        task.checkpoint();
        vehicle_ = scene.at("vehicle");
        view["vehicle"] = vehicle_;
        if (view["connected"] == true && HasFields(vehicle_))
        {
            CheckFields(vehicle_);
            task.report(L"正在读取 UE 资源…");
            Json request = {{"op", "read"}, {"vehicle", vehicle_}};
            if (quiet)
                request["quiet"] = true;
            const bool incremental = hello_.value("itemSync", false);
            if (incremental)
                request["incremental"] = true;
            auto reply = Request(std::move(request), task);
            if (incremental)
            {
                cursor_ = reply.at("cursor").get<std::string>();
                if (cursor_.empty())
                    throw std::runtime_error("UE 未返回有效的增量比对版本。");
            }
            remote = std::move(reply.at("items"));
            if (incremental && hello_.value("hullItemSync", false))
            {
                ExpandHullItems(scene.at("items"), false);
                ExpandHullItems(remote, true);
            }
            view["empty"] = reply.value("empty", false);
            view["blueprintPaths"] = reply.value("blueprintPaths", Json::array());
            task.report(L"正在计算 Max 节点指纹…");
            const auto& localItems = scene.at("items");
            for (const auto& item : localItems)
            {
                task.checkpoint();
                task.progress(localVersions_.size(), localItems.size());
                localVersions_.emplace(item.at("id").get<std::string>(), LocalVersion(item));
                if (incremental)
                    localHeaders_[item.at("id").get<std::string>()] = Header(item, item.at("id") == Collider);
            }
            if (!localItems.empty())
                task.progress(localItems.size(), localItems.size());
            for (const auto& item : remote)
            {
                const auto id = item.at("id").get<std::string>();
                remoteVersions_.emplace(id, item.at("revision").get<std::string>());
                if (incremental)
                {
                    remoteHeaders_[id] = Header(item, true);
                    remoteData_[id] = Json::to_cbor(item);
                }
            }
            compared_ = true;
        }
    }
    catch (const WyMaxSceneChanged& e)
    {
        compared_ = false;
        task.checkpoint();
        if (quiet && IsConnected())
        {
            retryQuietRefresh_ = true;
            return nullptr;
        }
        view["error"] = e.what();
    }
    catch (const std::exception& e)
    {
        compared_ = false;
        task.checkpoint();
        view["error"] = e.what();
    }
    // A failed remote read still leaves the local outline and node selection usable.
    const bool cache = CanPoll();
    if (cache)
    {
        localNodes_ = scene.at("outlineNodes");
        baseView_ = view;
    }
    view["rows"] = Outline(view.at("vehicle"), scene.at("items"), remote, scene.at("outlineNodes"), compared_,
                           cache && hello_.value("hullItemSync", false), task,
                           nullptr, cache ? &statuses_ : nullptr);
    if (!IsConnected())
        view["connected"] = false;
    return view;
}
void WyBridgeClient::SetVehicle(const Json& fields, const WyBridgeTask& task)
{
    task.checkpoint();
    CheckFields(fields);
    task.report(L"正在向 UE 验证目标路径…");
    Connect(task);
    // Validate names against UE before recording the metadata in the Max scene.
    Request({{"op", "validate"}, {"vehicle", fields}}, task);
    task.checkpoint();
    task.report(L"正在应用 Max 载具信息…");
    task.writeOnMain([&fields]
    {
        WySetVehicleFields(fields);
        return Json(nullptr);
    });
    SetSessionVehicleName(fields.at("name").get<std::string>());
    compared_ = false;
}
bool WyBridgeClient::CanPoll() const
{
    return IsConnected() && (retryQuietRefresh_ || (compared_ && !cursor_.empty()));
}
bool WyBridgeClient::IsConnected() const
{
    return online_;
}

void WyBridgeClient::MonitorConnection()
{
    WyBridgeTask heartbeat;
    heartbeat.checkpoint = [] {};
    for (;;)
    {
        std::string vehicleName;
        {
            std::unique_lock lock(monitorMutex_);
            monitorWake_.wait_for(lock, std::chrono::milliseconds(350));
            if (stopping_)
                return;
            vehicleName = sessionVehicleName_;
        }
        if (!IsConnected())
            continue;
        std::unique_lock io(ioMutex_, std::try_to_lock);
        if (!io.owns_lock() || !IsConnected())
            continue;
        // On a request/reply stream, an idle readable socket means closure or
        // unexpected bytes. No scene window or blocking UI call is required.
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socket_, &readable);
        timeval immediate{};
        if (select(0, &readable, nullptr, nullptr, &immediate) != 0)
        {
            CloseSocket(true);
            continue;
        }
        if (!heartbeatSupported_ || (GetTickCount64() - lastPing_ < heartbeatIntervalMs_ && vehicleName == advertisedName_))
            continue;
        try
        {
            DWORD timeout = heartbeatTimeoutMs_;
            setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&timeout), sizeof(timeout));
            auto bytes = Json{{"op", "ping"}, {"vehicleName", vehicleName}}.dump();
            TransferFrame(bytes, heartbeat);
            DecodeReply(bytes);
            timeout = 0;
            setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&timeout), sizeof(timeout));
            advertisedName_ = std::move(vehicleName);
            lastPing_ = GetTickCount64();
        }
        catch (...)
        {
            CloseSocket(true);
        }
    }
}

std::string WyBridgeClient::OpenSession(const WyBridgeTask& task, bool reconnect)
{
    if (reconnect)
    {
        std::lock_guard io(ioMutex_);
        CloseSocket(false);
        compared_ = retryQuietRefresh_ = false;
    }
    Connect(task);
    return hello_.at("project").get<std::string>();
}

Json WyBridgeClient::CachedView(const WyBridgeTask& task) const
{
    Json view = baseView_;
    view["rows"] = Outline(vehicle_, localHeaders_, remoteHeaders_, localNodes_, true, hello_.value("hullItemSync", false),
                           task, &statuses_);
    return view;
}

namespace
{
// The roster is enough to update the group row after a single-child edit.
// Geometry and version guards for addressable hulls live on their own records.
void PatchHullRoster(Json& headers, const std::string& id, bool remote)
{
    if (!headers.contains(Collider))
    {
        if (!headers.contains(id)) return;
        Json group = {{"id", Collider}, {"name", Collider}, {"lod", 0}, {"kind", "physics"},
                      {"data", {{"shapes", Json::array()}}}};
        if (remote)
        {
            group["hullRevisions"] = Json::object();
            if (headers.at(id).contains("asset")) group["asset"] = headers.at(id).at("asset");
        }
        headers[Collider] = std::move(group);
    }
    auto& group = headers.at(Collider);
    if (!HasNamedHulls(group, remote)) return;
    const std::string name = id.substr(sizeof(HullPrefix) - 1);
    auto& members = group.at("data").at("shapes");
    auto member = std::find_if(members.begin(), members.end(), [&](const Json& s) { return s.at("name") == name; });
    if (headers.contains(id))
    {
        if (member == members.end()) members.push_back({{"name", name}});
        if (remote) group.at("hullRevisions")[name] = headers.at(id).at("revision");
    }
    else
    {
        if (member != members.end()) members.erase(member);
        if (remote) group.at("hullRevisions").erase(name);
    }
}
}

void WyBridgeClient::MergeRemote(const Json& reply, std::set<std::string>& dirty)
{
    const bool split = hello_.value("hullItemSync", false);
    auto erase = [&](const std::string& id)
    {
        if (remoteHeaders_.contains(id))
        {
            remoteVersions_.erase(id);
            remoteData_.erase(id);
            remoteHeaders_.erase(id);
            statuses_.erase(id);
            dirty.insert(id);
        }
    };
    auto upsert = [&](const Json& item)
    {
        const auto& id = item.at("id").get_ref<const std::string&>();
        const auto& revision = item.at("revision").get_ref<const std::string&>();
        const auto previous = remoteVersions_.find(id);
        // A partial write may advance the aggregate guard without delivering its geometry.
        if (previous != remoteVersions_.end() && previous->second == revision &&
            !(split && id == Collider && remoteHeaders_.at(id).value("revision", "") != revision))
            return;
        dirty.insert(id);
        statuses_.erase(id);
        remoteHeaders_[id] = Header(item, true);
        remoteData_[id] = Json::to_cbor(item);
        remoteVersions_[id] = revision;
    };
    auto reconcileChildren = [&](const Json* parent)
    {
        std::set<std::string> gone;
        for (const auto& [id, version] : remoteVersions_)
            if (IsHull(id)) gone.insert(id);
        if (parent && HasNamedHulls(*parent, true))
            for (const auto& shape : parent->at("data").at("shapes"))
            {
                auto child = HullItem(*parent, shape);
                gone.erase(child.at("id").get_ref<const std::string&>());
                upsert(child);
            }
        for (const auto& id : gone) erase(id);
    };
    for (const auto& removed : reply.at("removed"))
    {
        const auto& id = removed.get_ref<const std::string&>();
        erase(id);
        if (split && id == Collider) reconcileChildren(nullptr);
        if (split && IsHull(id)) PatchHullRoster(remoteHeaders_, id, true);
    }
    for (const auto& item : reply.at("items"))
    {
        const auto& id = item.at("id").get_ref<const std::string&>();
        upsert(item);
        if (split && id == Collider) reconcileChildren(&item);
        if (split && IsHull(id)) PatchHullRoster(remoteHeaders_, id, true);
    }
    if (split && reply.contains("bodyColliderRevision") && remoteHeaders_.contains(Collider))
        remoteVersions_[Collider] = reply.at("bodyColliderRevision").get<std::string>();
    if (reply.contains("empty"))
        baseView_["empty"] = reply.at("empty");
    else if (!remoteVersions_.empty())
        baseView_["empty"] = false;
    if (reply.contains("blueprintPaths"))
        baseView_["blueprintPaths"] = reply.at("blueprintPaths");
}

void WyBridgeClient::Recompare(Json& scene, const std::set<std::string>& ids, const WyBridgeTask& task)
{
    std::set<std::string> affected(ids);
    const bool split = hello_.value("hullItemSync", false);
    if (split && ids.contains(Collider))
    {
        ExpandHullItems(scene.at("items"), false);
        for (const auto& [id, version] : localVersions_)
            if (IsHull(id)) affected.insert(id);
        for (const auto& item : scene.at("items"))
            if (IsHull(item.at("id").get_ref<const std::string&>())) affected.insert(item.at("id"));
    }
    const auto fetched = ById(scene.at("items"));
    const auto& vehicleName = vehicle_.at("name").get_ref<const std::string&>();
    for (const auto& id : affected)
    {
        task.checkpoint();
        const Json* local = Lookup(fetched, id);
        if (!local)
        {
            localHeaders_.erase(id);
            localVersions_.erase(id);
            statuses_.erase(id);
            continue;
        }
        const auto fingerprint = LocalVersion(*local);
        const auto previous = localVersions_.find(id);
        if (previous != localVersions_.end() && previous->second == fingerprint && statuses_.contains(id) &&
            !(split && id == Collider))
            continue;
        const auto remote = remoteData_.find(id);
        Json payload;
        if (remote != remoteData_.end())
            payload = Json::from_cbor(remote->second);
        statuses_[id] = Compare(local, payload.is_null() ? nullptr : &payload, true, vehicleName);
        localVersions_[id] = fingerprint;
        localHeaders_[id] = Header(*local, id == Collider);
    }
    localNodes_ = scene.at("outlineNodes");
    if (!split || (!affected.contains(Collider) && std::none_of(affected.begin(), affected.end(), IsHull))) return;
    if (!affected.contains(Collider))
        for (const auto& id : affected)
            if (IsHull(id)) PatchHullRoster(localHeaders_, id, false);
    if (localHeaders_.contains(Collider) && remoteHeaders_.contains(Collider) &&
        HasNamedHulls(localHeaders_.at(Collider), false) && HasNamedHulls(remoteHeaders_.at(Collider), true))
    {
        bool equal = localHeaders_.at(Collider).at("data").at("shapes").size() ==
                     remoteHeaders_.at(Collider).at("data").at("shapes").size();
        for (const auto& shape : localHeaders_.at(Collider).at("data").at("shapes"))
        {
            auto id = HullPrefix + shape.at("name").get<std::string>();
            equal &= statuses_.contains(id) && statuses_.at(id) == "equal" && remoteHeaders_.contains(id);
        }
        statuses_[Collider] = equal ? "equal" : "different";
    }
}

Json WyBridgeClient::Poll(const WyBridgeTask& task, const std::set<std::string>& dirtyIds, bool rescanAll)
{
    if (retryQuietRefresh_)
        return Refresh(task, false, {}, true);
    if (!CanPoll())
        return nullptr;
    auto reply = Request({{"op", "changes"}, {"vehicle", vehicle_}, {"cursor", cursor_}}, task);
    if (reply.value("reset", false))
        return Refresh(task, false, {}, true);
    afterDirty_.insert(dirtyIds.begin(), dirtyIds.end());
    pendingRescan_ |= rescanAll;
    const bool wasPending = baseView_.value("pending", false);
    // UE may still be checking another package. Apply the confirmed changes
    // now; each direction verifies the actual selected versions when it writes.
    baseView_["pending"] = reply.value("pending", false);
    rescanAll = pendingRescan_;
    const auto next = reply.at("cursor").get<std::string>();
    if (next.empty())
        throw std::runtime_error("UE 返回的增量版本无效，请重新比对。");
    try
    {
        const auto empty = baseView_.at("empty");
        const auto paths = baseView_.at("blueprintPaths");
        MergeRemote(reply, afterDirty_);
        if (!afterDirty_.empty() || rescanAll)
        {
            auto scene = WyReadSceneItems(task.onMain, true, rescanAll ? nullptr : &afterDirty_);
            if (scene.at("vehicle") != vehicle_)
                return Refresh(task, false, {}, true);
            if (rescanAll)
            {
                for (auto it = localHeaders_.begin(); it != localHeaders_.end(); ++it)
                    afterDirty_.insert(it.key());
                for (const auto& item : scene.at("items"))
                    afterDirty_.insert(item.at("id").get<std::string>());
            }
            Recompare(scene, afterDirty_, task);
        }
        const bool changed = wasPending != baseView_.at("pending").get<bool>() || !afterDirty_.empty() ||
                             rescanAll || empty != baseView_.at("empty") ||
                             paths != baseView_.at("blueprintPaths");
        auto view = changed ? CachedView(task) : Json(nullptr);
        cursor_ = next;
        afterDirty_.clear();
        pendingRescan_ = false;
        return view;
    }
    catch (const WyMaxSceneChanged&)
    {
        // The last displayed versions still guard both directions. Keep the
        // dirty IDs and cursor so the next quiet tick reads a coherent scene.
        return nullptr;
    }
    catch (...)
    {
        compared_ = false;
        throw;
    }
}

Json WyBridgeClient::AfterOperation(const WyBridgeTask& task)
{
    if (!CanPoll())
        return Refresh(task);
    try
    {
        if (!verifyRemote_.empty())
        {
            auto checked = Request({{"op", "readItems"}, {"vehicle", vehicle_}, {"ids", verifyRemote_}}, task);
            if (checked.value("pending", false) || checked.value("reset", false))
                throw std::runtime_error("UE 资源正在更新，请重新比对。");
            MergeRemote(checked, afterDirty_);
            verifyRemote_.clear();
        }
        if (!afterDirty_.empty())
        {
            auto scene = WyReadSceneItems(task.onMain, true, &afterDirty_);
            if (scene.at("vehicle") != vehicle_)
                return Refresh(task);
            Recompare(scene, afterDirty_, task);
        }
        auto view = CachedView(task);
        afterDirty_.clear();
        return view;
    }
    catch (const WyMaxSceneChanged&)
    {
        // Poll will finish the pending comparison once the artist stops editing.
        throw;
    }
    catch (...)
    {
        compared_ = false;
        throw;
    }
}

bool WyBridgeClient::LocalMatches(const std::string& id, const Json* item) const
{
    const auto seen = localVersions_.find(id);
    if (id == Collider && hello_.value("hullItemSync", false) && item && HasNamedHulls(*item, false) &&
        localHeaders_.contains(Collider) && HasNamedHulls(localHeaders_.at(Collider), false))
    {
        // A pull can update one child without reading its siblings. Validate a later
        // whole-group operation against the last *displayed* members and their order.
        const auto& shapes = item->at("data").at("shapes");
        if (shapes.size() != localHeaders_.at(Collider).at("data").at("shapes").size()) return false;
        size_t index = 0;
        if (localNodes_.contains(Collider))
        {
            const auto& nodes = localNodes_.at(Collider);
            for (size_t i = 1; i < nodes.size(); ++i)
            {
                const auto& name = nodes[i].at("name").get_ref<const std::string&>();
                if (!localHeaders_.contains(HullPrefix + name)) continue;
                if (index >= shapes.size() || shapes[index++].at("name") != name) return false;
            }
        }
        if (index != shapes.size()) return false;
        for (const auto& shape : shapes)
        {
            const auto child = HullItem(*item, shape);
            const auto cached = localVersions_.find(child.at("id").get_ref<const std::string&>());
            if (cached == localVersions_.end() || cached->second != LocalVersion(child)) return false;
        }
        return true;
    }
    return item ? seen != localVersions_.end() && LocalVersion(*item) == seen->second : !localHeaders_.contains(id);
}

bool WyBridgeClient::RunUserTask(const WyBridgeTask& task, const std::function<void(const WyBridgeTask&)>& work)
{
    if (!IsConnected() || !hello_.value("taskQueue", false))
    {
        work(task);
        return true;
    }

    static std::atomic<unsigned long long> nextId{0};
    const std::string id = std::to_string(++nextId);
    auto control = [&](const char* op) { return Request({{"op", op}, {"taskId", id}}, task); };
    auto reply = control("beginTask");
    bool running = reply.value("state", "") == "running";
    try
    {
        while (!running)
        {
            const auto state = reply.at("state").get<std::string>();
            if (state != "queued" && state != "ready")
                throw std::runtime_error("UE 返回了未知的排队状态。");
            if (task.waitCancelled() || (state == "ready" && !task.leaveWaiting()))
            {
                control("cancelTask");
                return false;
            }
            if (state == "ready")
            {
                if (control("startTask").at("state") != "running")
                    throw std::runtime_error("UE 未确认开始执行。");
                running = true;
                break;
            }
            task.waitingForTurn(reply.at("position").get<int>());
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            task.checkpoint();
            if (!task.waitCancelled())
                reply = control("taskStatus");
        }
        WyBridgeTask execution = task;
        execution.transferId = id;
        execution.report(L"正在执行…");
        work(execution);
    }
    catch (...)
    {
        // If the connection or scene was lost, closing the socket also removes
        // the server-side entry. Never leave a lease behind on a live connection.
        try { control(running ? "endTask" : "cancelTask"); }
        catch (...) { Interrupt(); }
        throw;
    }
    try { control("endTask"); }
    catch (...) { Interrupt(); throw; }
    return true;
}

void WyBridgeClient::SyncSelected(const std::vector<std::string>& ids, bool toUE, const WyBridgeTask& task)
{
    std::set<std::string> selected(ids.begin(), ids.end());
    if (selected.contains(Collider)) std::erase_if(selected, IsHull);
    auto checked = selected;
    if (selected.empty())
        return;
    bool needsBones = false, needsRoot = false;
    for (const auto& id : selected)
    {
        const auto& source = toUE ? localHeaders_ : remoteHeaders_;
        if (source.contains(id))
        {
            const auto& kind = source.at(id).at("kind");
            needsBones |= kind == "skeletalPart";
            needsRoot |= kind == "skeletalPart" || kind == "physics" || kind == "physicsHull";
        }
    }
    if (needsRoot)
        checked.insert("Root");
    const bool hasHull = std::any_of(selected.begin(), selected.end(), IsHull);
    if (hasHull && !hello_.value("hullItemSync", false))
        throw std::runtime_error("当前 UE 插件仅支持整组碰撞同步。请更新 UE 插件。");
    if (pendingRescan_ || (hasHull && afterDirty_.contains(Collider)) ||
        (selected.contains(Collider) && std::any_of(afterDirty_.begin(), afterDirty_.end(), IsHull)) ||
        std::any_of(checked.begin(), checked.end(),
                                      [this](const auto& id) { return afterDirty_.contains(id); }))
        throw std::runtime_error("所选节点正在复核，请检查更新后的大纲再同步。");
    afterDirty_.insert(checked.begin(), checked.end());
    Json fetched = Json::array();
    if (!toUE)
    {
        task.report(L"正在读取所选 UE 节点…");
        auto reply = Request({{"op", "readItems"}, {"vehicle", vehicle_}, {"ids", checked}, {"userSync", true}}, task);
        if (reply.value("pending", false) || reply.value("reset", false))
            throw std::runtime_error("UE 资源正在更新，请重新比对。");
        fetched = std::move(reply.at("items"));
        const auto live = ById(fetched);
        for (const auto& id : checked)
        {
            const auto* item = Lookup(live, id);
            const auto seen = remoteVersions_.find(id);
            if (bool(item) != (seen != remoteVersions_.end()) || (item && item->at("revision") != seen->second))
            {
                verifyRemote_.insert(checked.begin(), checked.end());
                throw std::runtime_error("UE 节点在比对后已改变，请检查更新后的大纲：" + id);
            }
        }
    }
    task.report(L"正在复核所选 Max 节点…");
    auto now = WyReadSceneItems(task.onMain, false, &checked);
    if (now.at("vehicle") != vehicle_)
        throw std::runtime_error("当前车辆信息已改变，请重新比对。");
    const auto local = ById(now.at("items")), remote = ById(fetched);
    const auto headers = ById(remoteHeaders_);
    Json changes = Json::array(), expected = Json::object();
    for (const auto& id : checked)
    {
        task.checkpoint();
        const auto* item = Lookup(local, id);
        if (!LocalMatches(id, item))
            throw std::runtime_error("Max 节点在比对后已改变，请检查更新后的大纲：" + id);
        expected[id] = remoteVersions_.contains(id) ? remoteVersions_.at(id) : "";
        if (!selected.contains(id))
            continue;
        // A legacy SK with no part mapping or a conflicting package name can
        // block several rows without providing an item with this exact ID.
        if (!Lookup(headers, id) && ScopeForComparison(headers, id, item))
            continue;
        // The exact geometry comparison is reusable only for the versions the
        // artist saw. The receiving side validates its version again at commit.
        const auto it = statuses_.find(id);
        const auto status = it != statuses_.end() ? it->second : (item ? "ueMissing" : "maxMissing");
        if (status != "different" && status != (toUE ? "ueMissing" : "maxMissing"))
            continue;
        const auto* source = toUE ? item : Lookup(remote, id);
        if (!source || source->contains("error") || source->value("unmatched", false))
            throw std::runtime_error("无法同步未匹配的节点：" + id);
        CheckMaterialSupport(item, hello_, toUE);
        changes.push_back(*source);
    }
    if (changes.empty())
        return;
    if (toUE)
    {
        if (hasHull) expected[Collider] = remoteVersions_.contains(Collider) ? remoteVersions_.at(Collider) : "";
        Json request = {{"op", "write"}, {"incremental", true}, {"userSync", true}, {"vehicle", vehicle_},
                        {"items", std::move(changes)}, {"expected", std::move(expected)}};
        const auto* root = Lookup(local, "Root");
        if (needsRoot && !selected.contains("Root") && !remoteVersions_.contains("Root") && root)
            request["skeleton"] = *root;
        task.report(L"正在写入所选 UE 资源…");
        verifyRemote_.insert(checked.begin(), checked.end());
        std::vector<std::string> written;
        for (const auto& item : request.at("items"))
            written.push_back(item.at("id").get<std::string>());
        auto reply = Request(std::move(request), task, true);
        if (reply.value("pending", false) || reply.value("reset", false))
            throw std::runtime_error("UE 尚未确认写入结果，请重新比对。");
        // Every written item must be read back from the live UE representation.
        const auto applied = ById(reply.at("items"));
        for (const auto& id : written)
            if (!applied.contains(id))
                throw std::runtime_error("UE 未返回所写节点的验证结果，请重新比对。");
        MergeRemote(reply, afterDirty_);
        verifyRemote_.clear();
    }
    else
    {
        if (needsBones && !Lookup(local, "Root") && !selected.contains("Root"))
        {
            const auto* root = Lookup(remote, "Root");
            if (!root || root->contains("error"))
                throw std::runtime_error("找不到已比对的参考骨架。");
            changes.push_back(*root);
        }
        for (const auto& item : changes)
            if (item.at("kind") == "skeleton")
                for (const auto& cached : localHeaders_)
                    if (cached.at("kind") == "skeletalPart" || cached.at("kind") == "physics")
                        afterDirty_.insert(cached.at("id").get<std::string>());
        task.checkpoint();
        task.report(L"正在写入所选 Max 节点…");
        WyWriteScene(changes, task.writeOnMain);
    }
}
void WyBridgeClient::Sync(const std::vector<std::string>& ids, bool toUE, const WyBridgeTask& task, bool firstCreate)
{
    task.checkpoint();
    if (!compared_)
        throw std::runtime_error("请先重新比对。");
    if (ids.empty())
        return;
    if (CanPoll() && !firstCreate)
    {
        SyncSelected(ids, toUE, task);
        return;
    }
    // Sample Max after waiting for UE. All writes are guarded by the panel's
    // scene generation, and local/remote versions must still match the preview.
    task.report(L"正在读取 UE 资源…");
    Json read = {{"op", "read"}, {"vehicle", vehicle_}};
    if (!toUE && !firstCreate)
        read["userSync"] = true;
    auto reply = Request(std::move(read), task);
    if (firstCreate && !reply.contains("blueprintPaths"))
        throw std::runtime_error("当前 UE 插件不支持创建车辆蓝图，请更新 UE 插件。");
    if (firstCreate && !reply.value("empty", false))
        throw std::runtime_error("目标车辆目录已有资源，请重新比对。");
    task.report(L"正在复核 Max 场景与所选节点…");
    auto now = WyReadScene(task.onMain);
    task.checkpoint();
    if (now.at("vehicle") != vehicle_)
        throw std::runtime_error("当前车辆信息已改变，请重新比对。");
    auto local = ById(now.at("items")), ue = ById(reply.at("items"));
    Json items = Json::array(), expected = Json::object();
    std::set<std::string> visited;
    task.report(L"正在检查所选节点的版本…");
    std::size_t processed = 0;
    const auto& vehicleName = vehicle_.at("name").get_ref<const std::string&>();
    for (const auto& id : ids)
    {
        task.checkpoint();
        task.progress(processed++, ids.size());
        if (!visited.insert(id).second)
            continue;
        auto l = Lookup(local, id), r = Lookup(ue, id);
        auto ol = localVersions_.find(id);
        auto previousUE = remoteVersions_.find(id);
        if (bool(l) != (ol != localVersions_.end()) || (l && LocalVersion(*l) != ol->second) ||
            bool(r) != (previousUE != remoteVersions_.end()) || (r && r->at("revision") != previousUE->second))
            throw std::runtime_error("所选项在比对后已改变，请重新比对：" + id);
        if (!l && !r)
            continue;
        const auto status = Compare(l, ScopeForComparison(ue, id, l), true, vehicleName);
        if (status != "different" && status != (toUE ? "ueMissing" : "maxMissing"))
            continue;
        CheckMaterialSupport(l, hello_, toUE);
        items.push_back(toUE ? *l : *r);
        expected[id] = r ? r->at("revision") : Json("");
    }
    if (!ids.empty())
        task.progress(ids.size(), ids.size());
    if (items.empty())
        return;
    if (toUE)
    {
        Json request = {{"op", "write"}, {"vehicle", vehicle_}, {"items", std::move(items)}, {"expected", std::move(expected)}};
        if (firstCreate)
            request["createVehicleBlueprints"] = true;
        else
            request["userSync"] = true;
        if (const auto* root = Lookup(local, "Root"))
            request["skeleton"] = *root;
        task.report(L"正在写入 UE 资源…");
        Request(std::move(request), task, true);
    }
    else
    {
        const bool needsBones =
            std::any_of(items.begin(), items.end(), [](const Json& item) { return item.at("kind") == "skeletalPart"; });
        if (needsBones && !Lookup(local, "Root") && !visited.contains("Root"))
        {
            const Json* root = Lookup(ue, "Root");
            const auto previous = remoteVersions_.find("Root");
            if (!root || previous == remoteVersions_.end() || root->at("revision") != previous->second ||
                root->contains("error"))
                throw std::runtime_error("找不到已比对的参考骨架。请重新比对 Root 后再接收蒙皮部件。");
            items.push_back(*root);
        }
        task.checkpoint();
        task.report(L"正在写入 Max 场景…");
        WyWriteScene(items, task.writeOnMain);
    }
    compared_ = false;
}
void WyBridgeClient::BuildCollider(const WyColliderBuildSettings& settings, const WyBridgeTask& task)
{
    task.report(L"正在连接 UE…");
    Connect(task);
    task.report(L"正在读取 LOD0 碰撞源网格…");
    const bool split = settings.split;
    const Json hullParameters = settings.HullParameters();
    Json hullSettings = hullParameters;
    hullSettings["mode"] = split ? "split" : "single";
    hullSettings["plane"] = split ? "manual" : "auto";
    Json worldZ;
    auto input = WyReadColliderInput(task.onMain, split ? &worldZ : nullptr);
    if (split)
    {
        hullSettings["splitZ"] = settings.worldZCm.value();
        hullSettings["worldZ"] = worldZ;
    }
    task.checkpoint();
    task.report(L"正在由 UE 构建凸包…");
    auto reply = Request({{"op", "hulls"}, {"settings", std::move(hullSettings)}, {"items", std::move(input)}}, task);
    if (!reply.value("hullSimplification", false) && hullParameters != WyColliderBuildSettings{}.HullParameters())
        throw std::runtime_error("当前 UE 插件未确认高级凸包参数。请更新 UE 插件后重新生成。");
    // Older UE plugins always cut along the vehicle's local Z axis.
    if (split && worldZ != Json::array({0, 0, 1, 0}) && reply.value("worldZ", Json()) != worldZ)
        throw std::runtime_error("UE 插件未确认 Max 世界 Z 切面。请更新 UE 插件后重新生成。");
    const auto& result = reply.at("items");
    if (!result.is_array() || result.size() != 1 || result[0].value("id", "") != "BodyCollider" ||
        result[0].at("data").at("shapes").empty())
        throw std::runtime_error("UE 没有返回有效的车身碰撞结果。");
    task.checkpoint();
    task.report(L"正在将凸包写入 Max 场景…");
    WyWriteScene(result, task.writeOnMain, &settings);
    if (CanPoll())
        afterDirty_.insert("BodyCollider");
    else
        compared_ = false;
}

WyHullCollapseResult WyBridgeClient::CollapseSelectedMeshes(const Json& selection, const WyBridgeTask& task)
{
    task.report(L"正在读取 Max 中选中的网格…");
    auto input = WyReadSelectedHullInputs(selection, task.onMain);
    WyHullCollapseResult result{0, std::move(input.errors)};
    if (input.items.empty())
    {
        if (result.errors.empty())
            throw std::runtime_error("请先在 Max 场景中选择需要塌陷的网格。");
        return result;
    }
    Connect(task);
    if (!hello_.value("collapseHulls", false))
        throw std::runtime_error("当前 UE 插件不支持塌陷所选网格，请更新 UE 插件。");
    task.report(L"正在由 UE 为每个网格生成凸包…");
    std::set<std::string> expected;
    for (const auto& item : input.items)
        expected.insert(item.at("id").get<std::string>());
    Json request = {{"op", "collapseHulls"}};
    request["items"] = std::move(input.items);
    const auto reply = Request(std::move(request), task);
    const auto entries = reply.find("items");
    if (entries == reply.end() || !entries->is_array() || entries->size() != expected.size())
        throw std::runtime_error("UE 返回的碰撞体数量与所选网格不匹配。");
    for (const auto& entry : *entries)
    {
        if (!entry.is_object() || !entry.contains("id") || !entry.at("id").is_string() ||
            !expected.erase(entry.at("id").get_ref<const std::string&>()))
            throw std::runtime_error("UE 返回的碰撞体与所选对象不匹配。");
    }
    task.checkpoint();
    task.report(L"正在用凸包替换 Max 中的原网格…");
    result.replaced = WyReplaceSelectedWithHulls(input.state, *entries, task.writeOnMain, result.errors);
    return result;
}
