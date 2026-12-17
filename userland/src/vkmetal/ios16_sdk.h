/*
 * What the Metal frontend (NativeBridgeMetalFrontend.mm) names of SDKs newer than ours (iPhoneOS 16.5): three
 * enumerations, with the values Metal gives them. The frontend only reads them from objects (reflection, a compile
 * option's mathMode), so on iOS 16.5 they are numbers the runtime never asks for. Force-included in the bundle only
 * (tools/mk-metal2vk.sh).
 */
#pragma once
#import <Foundation/Foundation.h>

#if !defined(__IPHONE_17_0) || __IPHONE_OS_VERSION_MAX_ALLOWED < 170000
/* iOS 17: MTLBindingAccess replaced MTLArgumentAccess, with the same values */
typedef NS_ENUM(NSUInteger, MTLBindingAccess) {
	MTLBindingAccessReadOnly = 0,
	MTLBindingAccessReadWrite = 1,
	MTLBindingAccessWriteOnly = 2,
};
#endif

#if !defined(__IPHONE_18_0) || __IPHONE_OS_VERSION_MAX_ALLOWED < 180000
/* iOS 18: MTLCompileOptions.mathMode and .mathFloatingPointFunctions */
typedef NS_ENUM(NSInteger, MTLMathMode) {
	MTLMathModeSafe = 0,
	MTLMathModeRelaxed = 1,
	MTLMathModeFast = 2,
};
typedef NS_ENUM(NSInteger, MTLMathFloatingPointFunctions) {
	MTLMathFloatingPointFunctionsFast = 0,
	MTLMathFloatingPointFunctionsPrecise = 1,
};
#endif
