#include "LoRaMeshPackets.hpp"

#include <memory>
#include <utility>
#include <vector>

#include "cJSON.h"
#include "mbedtls/base64.h"

namespace jc4880::lora_mesh {
namespace {

bool is_pair_control_packet(PacketKind kind)
{
    switch (kind) {
        case PacketKind::PairRequest:
        case PacketKind::PairAccept:
        case PacketKind::PairReject:
        case PacketKind::Unpair:
        case PacketKind::PairConfirm:
            return true;
        default:
            return false;
    }
}

int hex_nibble_value(char value)
{
    if ((value >= '0') && (value <= '9')) {
        return value - '0';
    }
    if ((value >= 'a') && (value <= 'f')) {
        return 10 + (value - 'a');
    }
    if ((value >= 'A') && (value <= 'F')) {
        return 10 + (value - 'A');
    }
    return -1;
}

bool hex_to_bytes(const std::string &hex, std::vector<uint8_t> &bytes)
{
    if ((hex.size() % 2U) != 0U) {
        return false;
    }

    bytes.clear();
    bytes.reserve(hex.size() / 2U);
    for (size_t index = 0; index < hex.size(); index += 2U) {
        const int high = hex_nibble_value(hex[index]);
        const int low = hex_nibble_value(hex[index + 1U]);
        if ((high < 0) || (low < 0)) {
            bytes.clear();
            return false;
        }
        bytes.push_back(static_cast<uint8_t>((high << 4) | low));
    }
    return true;
}

std::string bytes_to_hex(const uint8_t *data, size_t size)
{
    // LoRaMeshCrypto authenticates the textual hex, so case is significant.
    static constexpr char kHexDigits[] = "0123456789ABCDEF";

    std::string hex;
    hex.reserve(size * 2U);
    for (size_t index = 0; index < size; ++index) {
        const uint8_t value = data[index];
        hex.push_back(kHexDigits[(value >> 4) & 0x0F]);
        hex.push_back(kHexDigits[value & 0x0F]);
    }
    return hex;
}

std::string hex_to_base64(const std::string &hex)
{
    std::vector<uint8_t> bytes;
    if (!hex_to_bytes(hex, bytes)) {
        return std::string();
    }

    std::string encoded;
    // mbedTLS writes a trailing NUL which is excluded from output_length.
    encoded.resize(((bytes.size() + 2U) / 3U) * 4U + 1U);
    size_t output_length = 0;
    if (mbedtls_base64_encode(reinterpret_cast<unsigned char *>(encoded.data()),
                              encoded.size(),
                              &output_length,
                              bytes.data(),
                              bytes.size()) != 0) {
        return std::string();
    }
    encoded.resize(output_length);
    return encoded;
}

std::string base64_to_hex(const std::string &encoded)
{
    if (encoded.empty() || (encoded.size() % 4U) != 0U || encoded.find_first_of(" \r\n\t") != std::string::npos) {
        return std::string();
    }

    std::vector<uint8_t> decoded(encoded.size());
    size_t output_length = 0;
    if (mbedtls_base64_decode(decoded.data(),
                              decoded.size(),
                              &output_length,
                              reinterpret_cast<const unsigned char *>(encoded.data()),
                              encoded.size()) != 0) {
        return std::string();
    }
    decoded.resize(output_length);
    return bytes_to_hex(decoded.data(), decoded.size());
}

bool add_base64(cJSON *object, const char *key, const std::string &hex)
{
    if (hex.empty()) {
        return true;
    }
    const std::string encoded = hex_to_base64(hex);
    return !encoded.empty() && cJSON_AddStringToObject(object, key, encoded.c_str()) != nullptr;
}

std::string read_string(const cJSON *object, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(item) && (item->valuestring != nullptr) ? std::string(item->valuestring) : std::string();
}

std::string read_string_alias(const cJSON *object, const char *short_key, const char *legacy_key)
{
    std::string value = read_string(object, short_key);
    if (value.empty() && (legacy_key != nullptr)) {
        value = read_string(object, legacy_key);
    }
    return value;
}

const cJSON *get_item_alias(const cJSON *object, const char *short_key, const char *legacy_key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, short_key);
    if ((item == nullptr) && (legacy_key != nullptr)) {
        item = cJSON_GetObjectItemCaseSensitive(object, legacy_key);
    }
    return item;
}

bool read_hex_field(const cJSON *root, const char *compact, const char *key, const char *legacy, std::string &hex)
{
    const cJSON *binary = cJSON_GetObjectItemCaseSensitive(root, compact);
    if (binary != nullptr) {
        if (!cJSON_IsString(binary) || !binary->valuestring) {
            return false;
        }
        hex = base64_to_hex(binary->valuestring);
        return !hex.empty();
    }

    const cJSON *item = get_item_alias(root, key, legacy);
    if (item == nullptr) {
        return true;
    }
    if (!cJSON_IsString(item) || !item->valuestring) {
        return false;
    }
    std::vector<uint8_t> bytes;
    if (!hex_to_bytes(item->valuestring, bytes)) {
        return false;
    }
    hex = bytes_to_hex(bytes.data(), bytes.size());
    return true;
}

template <typename T>
bool read_unsigned(const cJSON *item, T &dest, double maximum)
{
    if (item == nullptr) {
        return true;
    }
    // cJSON's valueint saturates at INT_MAX. Decode the unsigned counter via valuedouble.
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= 0 && item->valuedouble <= maximum)) {
        return false;
    }
    dest = static_cast<T>(item->valuedouble);
    return static_cast<double>(dest) == item->valuedouble;
}

} // namespace

bool encode_mesh_packet(const MeshPacket &packet, std::string &encoded)
{
    const bool control = is_pair_control_packet(packet.kind);
    const bool private_chat = packet.kind == PacketKind::PrivateChat;
    if (packet.sender_id.empty() || (packet.pair_id.empty() && (control || packet.msg_id.empty()))) {
        return false;
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> object(cJSON_CreateObject(), cJSON_Delete);
    cJSON *root = object.get();
    if (!root) {
        return false;
    }

    const auto add = [root](const char *key, const std::string &value) {
        return value.empty() || (value.find('\0') == std::string::npos &&
                                 cJSON_AddStringToObject(root, key, value.c_str()) != nullptr);
    };
    if (!add("k", packet_kind_name(packet.kind)) || !add("sid", packet.sender_id) ||
        (!control && !private_chat && !add("sn", packet.sender_name)) ||
        !add("tid", packet.target_id) || !add("pid", packet.pair_id) || !add("cid", packet.chat_id)) {
        return false;
    }
    if (!control && (!add("m", packet.msg_id) ||
                     !cJSON_AddNumberToObject(root, "ts", static_cast<double>(packet.timestamp_ms)) ||
                     !cJSON_AddNumberToObject(root, "t", packet.ttl) ||
                     !cJSON_AddBoolToObject(root, "e", packet.encrypted))) {
        return false;
    }
    if (private_chat && packet.message_number != 0U &&
        !cJSON_AddNumberToObject(root, "mn", static_cast<double>(packet.message_number))) {
        return false;
    }
    if (!add("rt", packet.receipt_type) || !add("rm", packet.receipt_message_id)) {
        return false;
    }
    if (control) {
        if (!add("p", packet.payload) || !add("n", packet.nonce_hex) ||
            !add_base64(root, "a64", packet.auth_hex) || !add_base64(root, "pk64", packet.public_key_hex) ||
            !add_base64(root, "epk64", packet.ephemeral_public_key_hex) ||
            !add_base64(root, "tpk64", packet.target_public_key_hex)) {
            return false;
        }
    } else {
        if (packet.encrypted) {
            // Never fall back to writing arbitrary plaintext into an encrypted packet.
            if (packet.payload.empty() || packet.nonce_hex.empty() || packet.auth_hex.empty() ||
                !add_base64(root, "p64", packet.payload) || !add_base64(root, "n64", packet.nonce_hex) ||
                !add_base64(root, "a64", packet.auth_hex)) {
                return false;
            }
        } else if (!add("p", packet.payload) || !add("n", packet.nonce_hex) || !add("a", packet.auth_hex)) {
            return false;
        }
        if (!private_chat && (!add("pk", packet.public_key_hex) || !add("epk", packet.ephemeral_public_key_hex) ||
                              !add("tpk", packet.target_public_key_hex))) {
            return false;
        }
    }

    char *json = cJSON_PrintUnformatted(root);
    if (!json) {
        return false;
    }
    encoded.assign(json);
    cJSON_free(json);
    return true;
}

bool decode_mesh_packet(const std::string &encoded, MeshPacket &output)
{
    if (encoded.find('\0') != std::string::npos) {
        return false;
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> object(
        cJSON_ParseWithOpts(encoded.c_str(), nullptr, true), cJSON_Delete);
    const cJSON *root = object.get();
    if (!cJSON_IsObject(root)) {
        return false;
    }
    MeshPacket packet;
    const std::string kind = read_string_alias(root, "k", "kind");
    if (kind == "public_chat") {
        packet.kind = PacketKind::PublicChat;
    } else if (kind == "private_chat") {
        packet.kind = PacketKind::PrivateChat;
    } else if (kind == "pair_request") {
        packet.kind = PacketKind::PairRequest;
    } else if (kind == "pair_accept") {
        packet.kind = PacketKind::PairAccept;
    } else if (kind == "pair_reject") {
        packet.kind = PacketKind::PairReject;
    } else if (kind == "unpair") {
        packet.kind = PacketKind::Unpair;
    } else if (kind == "pair_confirm") {
        packet.kind = PacketKind::PairConfirm;
    } else if (kind == "ack") {
        packet.kind = PacketKind::Ack;
    } else if (kind == "hello") {
        packet.kind = PacketKind::Hello;
    } else if (kind == "presence") {
        packet.kind = PacketKind::Presence;
    } else {
        return false;
    }

    packet.sender_id = read_string_alias(root, "sid", "sender_id");
    packet.sender_name = read_string_alias(root, "sn", "sender_name");
    packet.target_id = read_string_alias(root, "tid", "target_id");
    packet.pair_id = read_string_alias(root, "pid", "pair_id");
    packet.chat_id = read_string_alias(root, "cid", "chat_id");
    packet.msg_id = read_string_alias(root, "m", "msg_id");
    packet.receipt_type = read_string_alias(root, "rt", "receipt_type");
    packet.receipt_message_id = read_string_alias(root, "rm", "receipt_message_id");
    if (packet.msg_id.empty() && is_pair_control_packet(packet.kind)) {
        packet.msg_id = packet.pair_id;
    }
    // Older unpair ACKs identify the exchange by pair_id alone.
    if (packet.sender_id.empty() || (packet.msg_id.empty() && packet.pair_id.empty())) {
        return false;
    }

    const cJSON *encrypted = get_item_alias(root, "e", "encrypted");
    if ((encrypted && !cJSON_IsBool(encrypted)) ||
        !read_unsigned(get_item_alias(root, "ts", "timestamp"), packet.timestamp_ms, 9007199254740991.0) ||
        !read_unsigned(get_item_alias(root, "t", "ttl"), packet.ttl, UINT8_MAX) ||
        !read_unsigned(get_item_alias(root, "mn", "message_number"), packet.message_number, UINT32_MAX)) {
        return false;
    }
    packet.encrypted = cJSON_IsTrue(encrypted);
    if (!read_hex_field(root, "n64", "n", "nonce", packet.nonce_hex) ||
        !read_hex_field(root, "a64", "a", "auth", packet.auth_hex) ||
        !read_hex_field(root, "pk64", "pk", "public_key", packet.public_key_hex) ||
        !read_hex_field(root, "epk64", "epk", "ephemeral_public_key", packet.ephemeral_public_key_hex) ||
        !read_hex_field(root, "tpk64", "tpk", "target_public_key", packet.target_public_key_hex)) {
        return false;
    }
    if (packet.encrypted) {
        if (!read_hex_field(root, "p64", "p", "payload", packet.payload) ||
            packet.payload.empty() || packet.nonce_hex.empty() || packet.auth_hex.empty()) {
            return false;
        }
    } else {
        if (cJSON_GetObjectItemCaseSensitive(root, "p64")) {
            return false;
        }
        packet.payload = read_string_alias(root, "p", "payload");
    }

    output = std::move(packet);
    return true;
}

} // namespace jc4880::lora_mesh
