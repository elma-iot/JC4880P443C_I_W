#include "LoRaMeshPackets.hpp"

#include <cstdlib>
#include <iostream>

using namespace jc4880::lora_mesh;

#define CHECK(expr) do { if (!(expr)) { std::cerr << __LINE__ << ": " #expr "\n"; return 1; } } while (0)

int main()
{
    MeshPacket packet;
    packet.sender_id = "1234ABCD";
    packet.sender_name = "P4-1234";
    packet.msg_id = "0123456789ABCDEF";
    packet.timestamp_ms = 1234567;
    packet.ttl = 4;
    packet.encrypted = true;
    packet.payload = "00FEAD";
    packet.nonce_hex = std::string(32, 'B');
    packet.auth_hex = std::string(64, 'C');

    std::string wire;
    MeshPacket decoded;
    CHECK(encode_mesh_packet(packet, wire));
    CHECK(wire.find(R"("p64":"AP6t")") != std::string::npos);
    CHECK(wire.find(R"("a64":)") != std::string::npos);
    CHECK(wire.find(R"("n64":)") != std::string::npos);
    CHECK(wire.size() <= 220);
    std::cout << "Encrypted public payload (3 ciphertext bytes) " << wire.size() << " bytes\n";
    CHECK(decode_mesh_packet(wire, decoded));
    CHECK(decoded.encrypted && decoded.payload == packet.payload && decoded.auth_hex == packet.auth_hex);
    CHECK(decoded.nonce_hex == packet.nonce_hex && decoded.sender_name == packet.sender_name);

    packet.kind = PacketKind::PrivateChat;
    packet.target_id = "87654321";
    packet.chat_id = std::string(64, 'A');
    packet.message_number = UINT32_MAX;
    packet.nonce_hex = std::string(48, 'D');
    packet.payload = std::string(156, 'E');
    CHECK(encode_mesh_packet(packet, wire));
    CHECK(wire.find(R"("p64":)") != std::string::npos);
    CHECK(wire.find(R"("sn":)") == std::string::npos);
    // This realistic private envelope still needs transport support above 220 bytes.
    std::cout << "Encrypted private payload (78 ciphertext bytes) " << wire.size() << " bytes\n";
    CHECK(wire.size() == 401);
    CHECK(decode_mesh_packet(wire, decoded));
    CHECK(decoded.kind == packet.kind && decoded.chat_id == packet.chat_id);
    CHECK(decoded.target_id == packet.target_id && decoded.message_number == UINT32_MAX);
    CHECK(decoded.nonce_hex == packet.nonce_hex && decoded.auth_hex == packet.auth_hex);
    CHECK(decoded.payload == packet.payload && decoded.msg_id == packet.msg_id);
    packet.payload = "unencoded message";
    CHECK(!encode_mesh_packet(packet, wire));

    packet = MeshPacket{};
    packet.kind = PacketKind::PairRequest;
    packet.sender_id = "1234ABCD";
    packet.target_id = "87654321";
    packet.pair_id = "ABCD1234";
    packet.public_key_hex = std::string(64, 'A');
    packet.ephemeral_public_key_hex = std::string(64, 'B');
    CHECK(encode_mesh_packet(packet, wire));
    CHECK(wire.size() == 180);
    CHECK(wire.find(R"("pk64":)") != std::string::npos);
    CHECK(decode_mesh_packet(wire, decoded));
    CHECK(decoded.public_key_hex == packet.public_key_hex && decoded.msg_id == packet.pair_id);
    CHECK(decoded.ephemeral_public_key_hex == packet.ephemeral_public_key_hex);
    CHECK(decoded.message_number == 0 && !decoded.encrypted && decoded.timestamp_ms == 0);
    packet.kind = PacketKind::PairAccept;
    packet.auth_hex = std::string(64, 'F');
    packet.public_key_hex.clear();
    CHECK(encode_mesh_packet(packet, wire));
    CHECK(wire.size() <= 220 && decode_mesh_packet(wire, decoded));
    CHECK(decoded.auth_hex == packet.auth_hex && decoded.ephemeral_public_key_hex == packet.ephemeral_public_key_hex);

    CHECK(decode_mesh_packet(R"({"kind":"ack","sender_id":"A","pair_id":"X","payload":"unpair"})", decoded));
    CHECK(decoded.kind == PacketKind::Ack && decoded.pair_id == "X");
    CHECK(decode_mesh_packet(R"({"kind":"public_chat","sender_id":"A","msg_id":"B","payload":"test","ttl":3})", decoded));
    CHECK(decoded.payload == "test" && decoded.ttl == 3);
    CHECK(decode_mesh_packet(R"({"k":"private_chat","sid":"A","m":"B","e":true,"p":"aa","n":"ab","a":"cD"})", decoded));
    CHECK(decoded.payload == "AA" && decoded.nonce_hex == "AB" && decoded.auth_hex == "CD");

    const std::string header = R"({"k":"public_chat","sid":"A","m":"C",)";
    for (const char *bad : {R"("a64":"!")", R"("n64":"AA")", R"("pk64":42)", R"("e":"true")",
                            R"("e":true,"p64":"AQ==")", R"("mn":4294967296)", R"("t":-1)", R"("t":256)",
                            R"("ts":1.5)", R"("ts":1e99)", R"("e":true,"p":"xx","n":"AA","a":"FF")"}) {
        CHECK(!decode_mesh_packet(header + bad + "}", decoded));
    }
    CHECK(!decode_mesh_packet(header + R"("p":"ok"}trailing)", decoded));
    CHECK(!decode_mesh_packet(header + R"("p":"ok"})" + '\0' + "junk", decoded));
    CHECK(decoded.msg_id == "B" && decoded.auth_hex == "CD");
    return 0;
}
