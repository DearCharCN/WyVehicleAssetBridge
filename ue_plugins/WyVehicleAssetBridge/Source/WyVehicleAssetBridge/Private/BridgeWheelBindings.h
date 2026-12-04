#pragma once

#include "CoreTypes.h"

struct FWyWheelBinding
{
    const TCHAR* Component;
    const TCHAR* WheelBone;
    const TCHAR* BrakeBone;
    bool bFront;
    bool bLeft;
};

// FGear axles are front, then rear; each axle supplies left, then right.
inline constexpr FWyWheelBinding WyVehicleWheels[] = {
    {TEXT("Front Wheel Left"),  TEXT("D_WheelFL"), TEXT("D_BrakeFL"), true, true},
    {TEXT("Front Wheel Right"), TEXT("D_WheelFR"), TEXT("D_BrakeFR"), true, false},
    {TEXT("Rear Wheel Left"),   TEXT("D_WheelBL"), TEXT("D_BrakeBL"), false, true},
    {TEXT("Rear Wheel Right"),  TEXT("D_WheelBR"), TEXT("D_BrakeBR"), false, false},
};
