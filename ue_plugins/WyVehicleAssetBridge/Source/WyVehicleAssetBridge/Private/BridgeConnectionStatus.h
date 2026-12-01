#pragma once

#include "CoreMinimal.h"

class SWyMaxConnectionButton;

struct FWyMaxPeerInfo
{
    uint64 SessionId;
    uint32 ProcessId;
    FString VehicleName;
};

class FWyConnectionStatus
{
public:
    void Register();
    void Shutdown();
    void SetPeers(const TArray<FWyMaxPeerInfo>& InPeers);
    TFunction<void(uint64)> Disconnect;

private:
    TArray<FWyMaxPeerInfo> Peers;
    TSharedPtr<SWyMaxConnectionButton> Widget;
};
