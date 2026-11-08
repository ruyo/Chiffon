#pragma once

#include "IDetailCustomization.h"

class FChiffonSettingDetails : public IDetailCustomization
{
public:
	static TSharedRef<IDetailCustomization> MakeInstance();
	virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override;
};
