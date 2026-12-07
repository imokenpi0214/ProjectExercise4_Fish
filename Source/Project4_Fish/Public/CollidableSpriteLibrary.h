#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "CollidableSpriteLibrary.generated.h"

class UBoxComponent;
class UPaperSpriteComponent;
class USceneComponent;

UCLASS()
class PROJECT4_FISH_API UCollidableSpriteLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category="Collidable|Collision")
	static void FitBoxToSprite(UBoxComponent* Box, UPaperSpriteComponent* Sprite, USceneComponent* Visual, const USceneComponent* PresentationPivot);
};
