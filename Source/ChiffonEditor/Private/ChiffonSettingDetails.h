#pragma once

#include "IDetailCustomization.h"

class IDetailLayoutBuilder;

class FChiffonSettingDetails : public IDetailCustomization
{
public:
	static TSharedRef<IDetailCustomization> MakeInstance();
	virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override;
};

/** Solver category of the character asset: Quality sets the iteration counts at once; the counts sit in a collapsed group. */
void ChiffonCustomizeSolverDetails(IDetailLayoutBuilder& Layout);
