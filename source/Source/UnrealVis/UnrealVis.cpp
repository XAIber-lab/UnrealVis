// Fill out your copyright notice in the Description page of Project Settings.

#include "UnrealVis.h"
#include "DatasetLoader.h"
#include "StartGallery.h"
#include "Modules/ModuleManager.h"

/**
 * The module exists only to own things that must be attached to the running application rather than
 * to a UObject: the mouse-wheel fly-speed listener, which has no actor to live on, and the poll that puts
 * the dataset slideshow on the main menu, which no Blueprint calls.
 */
class FUnrealVisModule : public FDefaultGameModuleImpl
{
public:
	virtual void StartupModule() override
	{
		UnrealVisRegisterFlySpeedWheel();
		UnrealVisRegisterStartGallery();
	}

	virtual void ShutdownModule() override
	{
		UnrealVisUnregisterStartGallery();
		UnrealVisUnregisterFlySpeedWheel();
	}
};

IMPLEMENT_PRIMARY_GAME_MODULE( FUnrealVisModule, UnrealVis, "UnrealVis" );
