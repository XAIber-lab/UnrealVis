#pragma once

#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "UIFixCommandlet.generated.h"

/**
 * Closes UI defects that live inside Blueprint assets, without opening the editor.
 *
 * The assets are binary and are not edited by hand: this goes through the editor's own
 * load -> modify -> compile -> save, the same path a person clicking in the editor would take, so the
 * package is written by the serializer that owns its format. Every fix states how many places it
 * expects to touch and refuses to save if the count differs.
 *
 *   UnrealEditor-Cmd.exe <uproject> -run=UIFix -mode=dump -asset=/Game/... [-filter=word]
 *   UnrealEditor-Cmd.exe <uproject> -run=UIFix -mode=fix [-dryrun]
 *
 * dump writes Saved/UIFix/<asset>.txt: every graph, node, pin, default and link (read only).
 */
UCLASS()
class UNREALVIS_API UUIFixCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UUIFixCommandlet();
	virtual int32 Main(const FString& Params) override;
};
