#pragma once

namespace SecretChats {

template <typename Media>
bool TransferPreview(Media *preview, Media *stored) {
	if (!preview || !stored || preview == stored) {
		return false;
	}
	if (const auto local = preview->activeMediaView()) {
		auto media = stored->createMediaView();
		media->collectLocalData(local.get());
		stored->owner().keepAlive(std::move(media));
	}
	return true;
}

} // namespace SecretChats
