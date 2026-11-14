#pragma once

#include "IDetailCustomization.h"

/** Cook cache Details: inputs grouped by cloth and body, plus a summary of the cooked result and a rebuild button. */
class FChiffonCookCacheDetails : public IDetailCustomization
{
public:
	static TSharedRef<IDetailCustomization> MakeInstance();
	virtual void CustomizeDetails(IDetailLayoutBuilder& Layout) override;
};
