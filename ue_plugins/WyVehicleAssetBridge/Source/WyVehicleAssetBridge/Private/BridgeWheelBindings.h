#pragma once

#include "CoreTypes.h"

struct FWyWheelBinding
{
    const TCHAR* Component;
    const TCHAR* WheelBone;
    const TCHAR* BrakeBone;
    bool bFront;
    double Yaw;
};

// FGear axles are front, then rear; each axle supplies left, then right.
inline constexpr FWyWheelBinding WyVehicleWheels[] = {
    {TEXT("Front Wheel Left"),  TEXT("D_WheelFL"), TEXT("D_BrakeFL"), true,  180.},
    {TEXT("Front Wheel Right"), TEXT("D_WheelFR"), TEXT("D_BrakeFR"), true,    0.},
    {TEXT("Rear Wheel Left"),   TEXT("D_WheelBL"), TEXT("D_BrakeBL"), false, 180.},
    {TEXT("Rear Wheel Right"),  TEXT("D_WheelBR"), TEXT("D_BrakeBR"), false,   0.},
};
