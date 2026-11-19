#pragma once

namespace ChiffonPhysicsAssetEditor
{
	/** Close editors opened through Chiffon before UE tears down UImportSubsystem. */
	void RegisterExitHandler();
	void UnregisterExitHandler();
	void CloseEditors();
}
