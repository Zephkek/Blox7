#ifndef BLOX7_UPDATE_GAME_PACE_H_
#define BLOX7_UPDATE_GAME_PACE_H_

#include <cstddef>

namespace blox7::update {

bool InGame();

void ExitWithRuntime();

void PaceDownload(std::size_t bytes);

void PaceWork();

}  // namespace blox7::update

#endif  // BLOX7_UPDATE_GAME_PACE_H_
