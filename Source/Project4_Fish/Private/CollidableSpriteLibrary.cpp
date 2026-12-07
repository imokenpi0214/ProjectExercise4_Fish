#include "CollidableSpriteLibrary.h"

#include "Components/BoxComponent.h"
#include "PaperSprite.h"
#include "PaperSpriteComponent.h"

void UCollidableSpriteLibrary::FitBoxToSprite(
	UBoxComponent* Box, UPaperSpriteComponent* Sprite, USceneComponent* Visual, const USceneComponent* PresentationPivot)
{
	if (!IsValid(Box) || !IsValid(Sprite) || !IsValid(Visual) || !IsValid(PresentationPivot) || !IsValid(Sprite->GetSprite()))
	{
		return;
	}

	const bool bVisualAttachedToBox = Visual->GetAttachParent() == Box;
	const USceneComponent* Root = PresentationPivot->GetAttachParent();
	if (!bVisualAttachedToBox && (!IsValid(Root) || Visual->GetAttachParent() != PresentationPivot))
	{
		return;
	}

	const FTransform VisualWorld = Visual->GetComponentTransform();
	// Evaluate the sprite at the neutral presentation pose, even during a zero-scale animation frame.
	const FTransform NeutralVisualWorld = bVisualAttachedToBox
		? VisualWorld
		: Visual->GetRelativeTransform() * Root->GetComponentTransform();
	const FTransform NeutralSpriteWorld = Sprite->GetRelativeTransform() * NeutralVisualWorld;
	const FMatrix SpriteInBox = NeutralSpriteWorld.ToMatrixWithScale() * Box->GetComponentTransform().ToInverseMatrixWithScale();
	const FBox SpriteBounds = Sprite->GetSprite()->GetRenderBounds().GetBox().TransformBy(SpriteInBox);
	const FVector SpriteExtent = SpriteBounds.GetExtent();
	if (SpriteExtent.X <= UE_SMALL_NUMBER || SpriteExtent.Y <= UE_SMALL_NUMBER)
	{
		return;
	}

	const FVector Offset(SpriteBounds.GetCenter().X, SpriteBounds.GetCenter().Y, 0.0);
	const FVector Extent(SpriteExtent.X, SpriteExtent.Y, Box->GetUnscaledBoxExtent().Z);
	FScopedMovementUpdate Move(Box, EScopedUpdate::DeferredUpdates);
	Box->SetBoxExtent(Extent, false);
	const FVector WorldOffset = Box->GetComponentTransform().TransformVector(Offset);
	if (bVisualAttachedToBox)
	{
		Visual->SetRelativeLocation(Visual->GetRelativeLocation() - Offset);
	}
	Box->AddWorldOffset(WorldOffset);
	Box->UpdateOverlaps();
}



