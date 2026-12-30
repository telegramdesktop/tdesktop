#pragma once

namespace Api {
struct MessageToSend;
struct MusicSelectionItem;
struct SendAction;
} // namespace Api

namespace SecretChats {

void SendLocation(Api::SendAction action, float64 lat, float64 lon);
void SendMusic(
	Api::MessageToSend &&message,
	const std::vector<Api::MusicSelectionItem> &items);

} // namespace SecretChats
