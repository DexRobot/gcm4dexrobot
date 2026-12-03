/**
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Oct 23rd, 2026
* Author: Zuo, Ruoyu
*
**/

#pragma once


#ifdef WIN32
#define EXPORT_API_DX21 __declspec(dllexport)
#define IMPORT_API_DX21 __declspec(dllimport)

#ifdef BUILD_DLL   // building the SDK -> export symbols masked by DEXHAND_API
#define DEXHAND_API    EXPORT_API_DX21
#else              // using the SDK  -> import symbols masked by DEXHAND_API
#define DEXHAND_API    IMPORT_API_DX21
#endif

#else              // Linux: no explicit export/import attribute
#define DEXHAND_API
#endif

namespace DexRobot
{

}
