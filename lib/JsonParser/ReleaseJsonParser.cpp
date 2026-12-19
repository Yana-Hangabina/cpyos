#include "ReleaseJsonParser.h"

#include <cstdlib>
#include <cstring>

namespace {

constexpr char OTA_NOTES_FORBIDDEN[] = "`*_#<>[]{}\\";

void safeCopy(char* dst, size_t dstSize, const char* src, size_t srcLen) {
  size_t n = srcLen < dstSize - 1 ? srcLen : dstSize - 1;
  memcpy(dst, src, n);
  dst[n] = '\0';
}

bool validReleaseNote(const char* value, const size_t len) {
  if (len == 0 || len >= ReleaseJsonParser::RELEASE_NOTE_SIZE || value[0] == ' ' || value[len - 1] == ' ') {
    return false;
  }
  for (size_t i = 0; i < len; ++i) {
    const auto c = static_cast<unsigned char>(value[i]);
    if (c < 0x20 || c == 0x7f || strchr(OTA_NOTES_FORBIDDEN, c) != nullptr) return false;
  }
  return true;
}

bool parseUnsigned(const char* value, const size_t len, uint32_t& out) {
  if (len == 0) return false;
  uint64_t parsed = 0;
  for (size_t i = 0; i < len; ++i) {
    if (value[i] < '0' || value[i] > '9') return false;
    parsed = parsed * 10 + static_cast<uint64_t>(value[i] - '0');
    if (parsed > UINT32_MAX) return false;
  }
  out = static_cast<uint32_t>(parsed);
  return true;
}

}  // namespace

ReleaseJsonParser::ReleaseJsonParser(const std::span<ReleaseNote> releaseNotes)
    : parser(JsonCallbacks{this, sOnKey, sOnString, sOnNumber, sOnBool, sOnNull, sOnObjectStart, sOnObjectEnd,
                           sOnArrayStart, sOnArrayEnd, nullptr}),
      releaseNotes(releaseNotes) {
  safeCopy(firmwareAssetName, sizeof(firmwareAssetName), "firmware.bin", sizeof("firmware.bin") - 1);
  reset();
}

void ReleaseJsonParser::reset() {
  parser.reset();
  position = Position::TOP_LEVEL;
  lastKey = LastKey::NONE;
  depth = 0;
  assetDepth = 0;
  releaseNotesDepth = 0;
  descriptorDepth = 0;
  tagName[0] = '\0';
  firmwareUrl[0] = '\0';
  firmwareSize = 0;
  tagFound = false;
  firmwareFound = false;
  unsupportedChannelFound = false;
  releaseNotesInvalid = false;
  clearReleaseNotes();
  currentAssetName[0] = '\0';
  currentAssetUrl[0] = '\0';
  currentAssetSize = 0;
  descriptorSeen = false;
  descriptorFound = false;
  descriptorMalformed = false;
  descriptorSchemaVersion = 0;
  descriptorChipId = 0;
  descriptorSize = 0;
  descriptorProduct[0] = '\0';
  descriptorBoardId[0] = '\0';
  descriptorArtifactKind[0] = '\0';
  descriptorAppVersion[0] = '\0';
  descriptorSha256[0] = '\0';
}

void ReleaseJsonParser::feed(const char* data, size_t len) { parser.feed(data, len); }

bool ReleaseJsonParser::foundTag() const { return tagFound; }
bool ReleaseJsonParser::foundFirmware() const { return firmwareFound; }
bool ReleaseJsonParser::foundUnsupportedChannel() const { return unsupportedChannelFound; }
bool ReleaseJsonParser::foundReleaseNotes() const { return releaseNotesFound; }
bool ReleaseJsonParser::foundDescriptor() const { return descriptorFound; }
bool ReleaseJsonParser::descriptorInvalid() const { return descriptorMalformed; }
const char* ReleaseJsonParser::getTagName() const { return tagName; }
const char* ReleaseJsonParser::getFirmwareUrl() const { return firmwareUrl; }
size_t ReleaseJsonParser::getReleaseNoteCount() const { return releaseNotesFound ? releaseNoteCount : 0; }
size_t ReleaseJsonParser::getFirmwareSize() const { return firmwareSize; }
uint32_t ReleaseJsonParser::getDescriptorSchemaVersion() const { return descriptorSchemaVersion; }
const char* ReleaseJsonParser::getDescriptorProduct() const { return descriptorProduct; }
const char* ReleaseJsonParser::getDescriptorBoardId() const { return descriptorBoardId; }
uint32_t ReleaseJsonParser::getDescriptorChipId() const { return descriptorChipId; }
const char* ReleaseJsonParser::getDescriptorArtifactKind() const { return descriptorArtifactKind; }
const char* ReleaseJsonParser::getDescriptorAppVersion() const { return descriptorAppVersion; }
const char* ReleaseJsonParser::getDescriptorSha256() const { return descriptorSha256; }
size_t ReleaseJsonParser::getDescriptorSize() const { return descriptorSize; }

bool ReleaseJsonParser::isDescriptorFieldKey(const LastKey key) {
  switch (key) {
    case LastKey::DESCRIPTOR_SCHEMA_VERSION:
    case LastKey::DESCRIPTOR_PRODUCT:
    case LastKey::DESCRIPTOR_BOARD_ID:
    case LastKey::DESCRIPTOR_CHIP_ID:
    case LastKey::DESCRIPTOR_ARTIFACT_KIND:
    case LastKey::DESCRIPTOR_APP_VERSION:
    case LastKey::DESCRIPTOR_SHA256:
    case LastKey::DESCRIPTOR_SIZE:
      return true;
    default:
      return false;
  }
}

bool ReleaseJsonParser::descriptorValueExpected() const {
  return position == Position::IN_DESCRIPTOR_OBJECT && descriptorDepth == 1 &&
         isDescriptorFieldKey(lastKey);
}

void ReleaseJsonParser::commitAsset() {
  if (strcmp(currentAssetName, firmwareAssetName) == 0) {
    memcpy(firmwareUrl, currentAssetUrl, sizeof(firmwareUrl));
    firmwareSize = currentAssetSize;
    firmwareFound = true;
  }
  currentAssetName[0] = '\0';
  currentAssetUrl[0] = '\0';
  currentAssetSize = 0;
}

void ReleaseJsonParser::clearReleaseNotes() {
  releaseNotesFound = false;
  releaseNoteCount = 0;
  for (auto& note : releaseNotes) note[0] = '\0';
}

void ReleaseJsonParser::commitReleaseNote(const char* value, const size_t len) {
  if (releaseNotesInvalid) return;
  if (!validReleaseNote(value, len) || releaseNoteCount >= releaseNotes.size()) {
    releaseNotesInvalid = true;
    clearReleaseNotes();
    return;
  }
  for (size_t i = 0; i < releaseNoteCount; ++i) {
    if (strlen(releaseNotes[i].data()) == len && memcmp(releaseNotes[i].data(), value, len) == 0) {
      releaseNotesInvalid = true;
      clearReleaseNotes();
      return;
    }
  }
  safeCopy(releaseNotes[releaseNoteCount].data(), releaseNotes[releaseNoteCount].size(), value, len);
  ++releaseNoteCount;
}

// -- SAX callbacks (static trampolines) -------------------------------------

void ReleaseJsonParser::sOnKey(void* ctx, const char* key, size_t len) {
  auto* self = static_cast<ReleaseJsonParser*>(ctx);

  switch (self->position) {
    case Position::TOP_LEVEL:
      if (self->depth == 1) {
        if (len == 8 && memcmp(key, "tag_name", 8) == 0)
          self->lastKey = LastKey::TAG_NAME;
        else if (len == 10 && memcmp(key, "ota_status", 10) == 0)
          self->lastKey = LastKey::OTA_STATUS;
        else if (len == 13 && memcmp(key, "release_notes", 13) == 0)
          self->lastKey = LastKey::RELEASE_NOTES;
        else if (len == 6 && memcmp(key, "assets", 6) == 0)
          self->lastKey = LastKey::ASSETS;
        else if (len == 10 && memcmp(key, "descriptor", 10) == 0)
          self->lastKey = LastKey::DESCRIPTOR;
        else
          self->lastKey = LastKey::NONE;
      }
      break;
    case Position::IN_RELEASE_NOTES_ARRAY:
      self->releaseNotesInvalid = true;
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_ASSET_OBJECT:
      if (self->assetDepth == 1) {
        if (len == 4 && memcmp(key, "name", 4) == 0)
          self->lastKey = LastKey::ASSET_NAME;
        else if (len == 20 && memcmp(key, "browser_download_url", 20) == 0)
          self->lastKey = LastKey::ASSET_URL;
        else if (len == 4 && memcmp(key, "size", 4) == 0)
          self->lastKey = LastKey::ASSET_SIZE;
        else
          self->lastKey = LastKey::NONE;
      }
      break;
    case Position::IN_DESCRIPTOR_OBJECT:
      if (self->descriptorDepth == 1) {
        if (len == 13 && memcmp(key, "schemaVersion", 13) == 0)
          self->lastKey = LastKey::DESCRIPTOR_SCHEMA_VERSION;
        else if (len == 7 && memcmp(key, "product", 7) == 0)
          self->lastKey = LastKey::DESCRIPTOR_PRODUCT;
        else if (len == 7 && memcmp(key, "boardId", 7) == 0)
          self->lastKey = LastKey::DESCRIPTOR_BOARD_ID;
        else if (len == 6 && memcmp(key, "chipId", 6) == 0)
          self->lastKey = LastKey::DESCRIPTOR_CHIP_ID;
        else if (len == 12 && memcmp(key, "artifactKind", 12) == 0)
          self->lastKey = LastKey::DESCRIPTOR_ARTIFACT_KIND;
        else if (len == 10 && memcmp(key, "appVersion", 10) == 0)
          self->lastKey = LastKey::DESCRIPTOR_APP_VERSION;
        else if (len == 6 && memcmp(key, "sha256", 6) == 0)
          self->lastKey = LastKey::DESCRIPTOR_SHA256;
        else if (len == 4 && memcmp(key, "size", 4) == 0)
          self->lastKey = LastKey::DESCRIPTOR_SIZE;
        else
          self->lastKey = LastKey::NONE;
      } else {
        self->lastKey = LastKey::NONE;
      }
      break;
    case Position::IN_ASSETS_ARRAY:
      break;
  }
}

void ReleaseJsonParser::sOnString(void* ctx, const char* value, size_t len) {
  auto* self = static_cast<ReleaseJsonParser*>(ctx);

  if (self->position == Position::IN_RELEASE_NOTES_ARRAY) {
    if (self->releaseNotesDepth == 0)
      self->commitReleaseNote(value, len);
    else
      self->releaseNotesInvalid = true;
    self->lastKey = LastKey::NONE;
    return;
  }

  if (self->position == Position::IN_DESCRIPTOR_OBJECT) {
    if (self->descriptorDepth == 1) {
      switch (self->lastKey) {
        case LastKey::DESCRIPTOR_PRODUCT:
          if (len < sizeof(self->descriptorProduct))
            safeCopy(self->descriptorProduct, sizeof(self->descriptorProduct), value, len);
          else
            self->descriptorMalformed = true;
          break;
        case LastKey::DESCRIPTOR_BOARD_ID:
          if (len < sizeof(self->descriptorBoardId))
            safeCopy(self->descriptorBoardId, sizeof(self->descriptorBoardId), value, len);
          else
            self->descriptorMalformed = true;
          break;
        case LastKey::DESCRIPTOR_ARTIFACT_KIND:
          if (len < sizeof(self->descriptorArtifactKind))
            safeCopy(self->descriptorArtifactKind, sizeof(self->descriptorArtifactKind), value, len);
          else
            self->descriptorMalformed = true;
          break;
        case LastKey::DESCRIPTOR_APP_VERSION:
          if (len < sizeof(self->descriptorAppVersion))
            safeCopy(self->descriptorAppVersion, sizeof(self->descriptorAppVersion), value, len);
          else
            self->descriptorMalformed = true;
          break;
        case LastKey::DESCRIPTOR_SHA256:
          if (len < sizeof(self->descriptorSha256))
            safeCopy(self->descriptorSha256, sizeof(self->descriptorSha256), value, len);
          else
            self->descriptorMalformed = true;
          break;
        case LastKey::DESCRIPTOR_SCHEMA_VERSION:
        case LastKey::DESCRIPTOR_CHIP_ID:
        case LastKey::DESCRIPTOR_SIZE:
          self->descriptorMalformed = true;
          break;
        default:
          break;
      }
    }
    self->lastKey = LastKey::NONE;
    return;
  }

  switch (self->lastKey) {
    case LastKey::TAG_NAME:
      if (self->position == Position::TOP_LEVEL && self->depth == 1) {
        safeCopy(self->tagName, sizeof(self->tagName), value, len);
        self->tagFound = true;
      }
      break;
    case LastKey::OTA_STATUS:
      if (self->position == Position::TOP_LEVEL && self->depth == 1 && len == 19 &&
          memcmp(value, "unsupported_channel", 19) == 0) {
        self->unsupportedChannelFound = true;
      }
      break;
    case LastKey::RELEASE_NOTES:
      self->clearReleaseNotes();
      break;
    case LastKey::ASSET_NAME:
      if (self->position == Position::IN_ASSET_OBJECT && self->assetDepth == 1)
        safeCopy(self->currentAssetName, sizeof(self->currentAssetName), value, len);
      break;
    case LastKey::ASSET_URL:
      if (self->position == Position::IN_ASSET_OBJECT && self->assetDepth == 1)
        safeCopy(self->currentAssetUrl, sizeof(self->currentAssetUrl), value, len);
      break;
    case LastKey::NONE:
    case LastKey::ASSETS:
    case LastKey::ASSET_SIZE:
    case LastKey::DESCRIPTOR:
    case LastKey::DESCRIPTOR_SCHEMA_VERSION:
    case LastKey::DESCRIPTOR_PRODUCT:
    case LastKey::DESCRIPTOR_BOARD_ID:
    case LastKey::DESCRIPTOR_CHIP_ID:
    case LastKey::DESCRIPTOR_ARTIFACT_KIND:
    case LastKey::DESCRIPTOR_APP_VERSION:
    case LastKey::DESCRIPTOR_SHA256:
    case LastKey::DESCRIPTOR_SIZE:
      break;
  }
  self->lastKey = LastKey::NONE;
}

void ReleaseJsonParser::sOnNumber(void* ctx, const char* value, size_t len) {
  auto* self = static_cast<ReleaseJsonParser*>(ctx);

  if (self->position == Position::IN_RELEASE_NOTES_ARRAY) self->releaseNotesInvalid = true;

  if (self->position == Position::IN_DESCRIPTOR_OBJECT) {
    if (self->descriptorDepth == 1) {
      uint32_t parsed = 0;
      switch (self->lastKey) {
        case LastKey::DESCRIPTOR_SCHEMA_VERSION:
          if (parseUnsigned(value, len, parsed))
            self->descriptorSchemaVersion = parsed;
          else
            self->descriptorMalformed = true;
          break;
        case LastKey::DESCRIPTOR_CHIP_ID:
          if (parseUnsigned(value, len, parsed))
            self->descriptorChipId = parsed;
          else
            self->descriptorMalformed = true;
          break;
        case LastKey::DESCRIPTOR_SIZE:
          if (parseUnsigned(value, len, parsed))
            self->descriptorSize = static_cast<size_t>(parsed);
          else
            self->descriptorMalformed = true;
          break;
        case LastKey::DESCRIPTOR_PRODUCT:
        case LastKey::DESCRIPTOR_BOARD_ID:
        case LastKey::DESCRIPTOR_ARTIFACT_KIND:
        case LastKey::DESCRIPTOR_APP_VERSION:
        case LastKey::DESCRIPTOR_SHA256:
          self->descriptorMalformed = true;
          break;
        default:
          break;
      }
    }
    self->lastKey = LastKey::NONE;
    return;
  }

  if (self->lastKey == LastKey::ASSET_SIZE && self->position == Position::IN_ASSET_OBJECT && self->assetDepth == 1) {
    self->currentAssetSize = static_cast<size_t>(strtoul(value, nullptr, 10));
  }
  self->lastKey = LastKey::NONE;
}

void ReleaseJsonParser::sOnBool(void* ctx, bool /*value*/) {
  auto* self = static_cast<ReleaseJsonParser*>(ctx);
  if (self->position == Position::IN_RELEASE_NOTES_ARRAY) self->releaseNotesInvalid = true;
  if (self->descriptorValueExpected()) self->descriptorMalformed = true;
  self->lastKey = LastKey::NONE;
}

void ReleaseJsonParser::sOnNull(void* ctx) {
  auto* self = static_cast<ReleaseJsonParser*>(ctx);
  if (self->position == Position::IN_RELEASE_NOTES_ARRAY) self->releaseNotesInvalid = true;
  if (self->descriptorValueExpected()) self->descriptorMalformed = true;
  self->lastKey = LastKey::NONE;
}

void ReleaseJsonParser::sOnObjectStart(void* ctx) {
  auto* self = static_cast<ReleaseJsonParser*>(ctx);

  switch (self->position) {
    case Position::TOP_LEVEL:
      if (self->lastKey == LastKey::DESCRIPTOR && self->depth == 1) {
        if (self->descriptorSeen) {
          self->descriptorMalformed = true;
          self->descriptorFound = false;
        }
        self->descriptorSeen = true;
        self->position = Position::IN_DESCRIPTOR_OBJECT;
        self->descriptorDepth = 1;
        self->lastKey = LastKey::NONE;
      } else {
        self->depth++;
        self->lastKey = LastKey::NONE;
      }
      break;
    case Position::IN_ASSETS_ARRAY:
      self->position = Position::IN_ASSET_OBJECT;
      self->assetDepth = 1;
      self->currentAssetName[0] = '\0';
      self->currentAssetUrl[0] = '\0';
      self->currentAssetSize = 0;
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_ASSET_OBJECT:
      self->assetDepth++;
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_RELEASE_NOTES_ARRAY:
      self->releaseNotesInvalid = true;
      self->releaseNotesDepth++;
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_DESCRIPTOR_OBJECT:
      if (self->descriptorDepth == 1 && isDescriptorFieldKey(self->lastKey)) {
        self->descriptorMalformed = true;
      }
      self->descriptorDepth++;
      self->lastKey = LastKey::NONE;
      break;
  }
}

void ReleaseJsonParser::sOnObjectEnd(void* ctx) {
  auto* self = static_cast<ReleaseJsonParser*>(ctx);

  switch (self->position) {
    case Position::TOP_LEVEL:
      if (self->depth > 0) self->depth--;
      break;
    case Position::IN_ASSET_OBJECT:
      self->assetDepth--;
      if (self->assetDepth == 0) {
        self->commitAsset();
        self->position = Position::IN_ASSETS_ARRAY;
      }
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_RELEASE_NOTES_ARRAY:
      if (self->releaseNotesDepth > 0) self->releaseNotesDepth--;
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_DESCRIPTOR_OBJECT:
      if (self->descriptorDepth > 0) self->descriptorDepth--;
      if (self->descriptorDepth == 0) {
        if (!self->descriptorMalformed) self->descriptorFound = true;
        self->position = Position::TOP_LEVEL;
      }
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_ASSETS_ARRAY:
      break;
  }
}

void ReleaseJsonParser::sOnArrayStart(void* ctx) {
  auto* self = static_cast<ReleaseJsonParser*>(ctx);

  switch (self->position) {
    case Position::TOP_LEVEL:
      if (self->lastKey == LastKey::RELEASE_NOTES && self->depth == 1) {
        const bool duplicate = self->releaseNotesFound;
        self->clearReleaseNotes();
        self->releaseNotesInvalid = duplicate || self->releaseNotes.empty();
        self->releaseNotesDepth = 0;
        self->position = Position::IN_RELEASE_NOTES_ARRAY;
      } else if (self->lastKey == LastKey::ASSETS && self->depth == 1) {
        self->position = Position::IN_ASSETS_ARRAY;
      } else {
        self->depth++;
      }
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_ASSET_OBJECT:
      self->assetDepth++;
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_RELEASE_NOTES_ARRAY:
      self->releaseNotesInvalid = true;
      self->releaseNotesDepth++;
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_DESCRIPTOR_OBJECT:
      if (self->descriptorDepth == 1 && isDescriptorFieldKey(self->lastKey)) {
        self->descriptorMalformed = true;
      }
      self->descriptorDepth++;
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_ASSETS_ARRAY:
      break;
  }
}

void ReleaseJsonParser::sOnArrayEnd(void* ctx) {
  auto* self = static_cast<ReleaseJsonParser*>(ctx);

  switch (self->position) {
    case Position::TOP_LEVEL:
      if (self->depth > 0) self->depth--;
      break;
    case Position::IN_ASSETS_ARRAY:
      self->position = Position::TOP_LEVEL;
      break;
    case Position::IN_RELEASE_NOTES_ARRAY:
      if (self->releaseNotesDepth > 0) {
        self->releaseNotesDepth--;
      } else {
        if (self->releaseNotesInvalid || self->releaseNoteCount < 2) {
          self->clearReleaseNotes();
        } else {
          self->releaseNotesFound = true;
        }
        self->position = Position::TOP_LEVEL;
      }
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_ASSET_OBJECT:
      self->assetDepth--;
      self->lastKey = LastKey::NONE;
      break;
    case Position::IN_DESCRIPTOR_OBJECT:
      if (self->descriptorDepth > 0) self->descriptorDepth--;
      self->lastKey = LastKey::NONE;
      break;
  }
}

void ReleaseJsonParser::setFirmwareAssetName(const char* name) {
  safeCopy(firmwareAssetName, sizeof(firmwareAssetName), name, strlen(name));
}
