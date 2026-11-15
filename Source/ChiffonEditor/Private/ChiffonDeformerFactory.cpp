#include "ChiffonDeformerFactory.h"
#include "ChiffonDeformer.h"

UChiffonDeformerFactory::UChiffonDeformerFactory()
{
	SupportedClass = UChiffonDeformer::StaticClass();
	bCreateNew = true;
	bEditAfterNew = true;
}

UObject* UChiffonDeformerFactory::FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn)
{
	return NewObject<UChiffonDeformer>(InParent, InClass, InName, Flags | RF_Transactional);
}
