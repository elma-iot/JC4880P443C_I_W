#include "LoRaMeshCrypto.hpp"
#include "LoRaMeshPackets.hpp"

#include <iostream>

using namespace jc4880::lora_mesh;

#define CHECK(expr) do { if (!(expr)) { std::cerr << __LINE__ << ": " #expr "\n"; return 1; } } while (0)

static bool transfer(const MeshPacket &sent, MeshPacket &received)
{
    std::string wire;
    return encode_mesh_packet(sent, wire) && decode_mesh_packet(wire, received);
}

static bool decrypt(RatchetState &receiver, const MeshPacket &packet, std::string &plain)
{
    return cryptoRatchetDecrypt(receiver, packet.message_number, packet.nonce_hex, packet.payload,
                                packet.auth_hex, plain);
}

static bool same_receiver(const RatchetState &a, const RatchetState &b)
{
    return a.recv_msg_no == b.recv_msg_no && a.recv_chain_key == b.recv_chain_key;
}

int main()
{
    const auto alice = cryptoGenerateIdentity();
    const auto bob = cryptoGenerateIdentity();
    CHECK(cryptoIdentityLooksValid(alice) && cryptoIdentityLooksValid(bob));
    CHECK(alice.device_id != bob.device_id);

    MeshPacket request, accept, at_bob, at_alice;
    std::string alice_secret, bob_secret;
    request.kind = PacketKind::PairRequest;
    request.sender_id = alice.device_id;
    request.target_id = bob.device_id;
    request.pair_id = cryptoGenerateNonceHex(4);
    request.public_key_hex = alice.public_key_hex;
    CHECK(cryptoGenerateEphemeralKeypair(request.ephemeral_public_key_hex, alice_secret));
    CHECK(transfer(request, at_bob));
    accept.kind = PacketKind::PairAccept;
    accept.sender_id = bob.device_id;
    accept.target_id = at_bob.sender_id;
    accept.pair_id = at_bob.pair_id;
    CHECK(cryptoGenerateEphemeralKeypair(accept.ephemeral_public_key_hex, bob_secret));
    std::array<uint8_t, kRatchetKeySize> key_a{}, key_b{};
    CHECK(cryptoDerivePairingSharedSecret(bob, bob_secret, at_bob.public_key_hex,
                                         at_bob.ephemeral_public_key_hex, false, key_b));
    CHECK(cryptoBuildPairAcceptAuthTag(key_b, accept.pair_id, bob.device_id, alice.device_id,
                                      bob.public_key_hex, accept.ephemeral_public_key_hex, accept.auth_hex));
    CHECK(transfer(accept, at_alice));
    CHECK(cryptoDerivePairingSharedSecret(alice, alice_secret, bob.public_key_hex,
                                         at_alice.ephemeral_public_key_hex, true, key_a));
    CHECK(key_a == key_b);
    std::string tag;
    CHECK(cryptoBuildPairAcceptAuthTag(key_a, request.pair_id, at_alice.sender_id, alice.device_id,
                                      bob.public_key_hex, at_alice.ephemeral_public_key_hex, tag));
    CHECK(tag == at_alice.auth_hex);

    RatchetState sender, receiver;
    CHECK(cryptoInitializeMiniRatchet(key_a, alice.device_id, "Alice", alice.public_key_hex,
                                     bob.device_id, "Bob", bob.public_key_hex, sender));
    CHECK(cryptoInitializeMiniRatchet(key_b, bob.device_id, "Bob", bob.public_key_hex,
                                     alice.device_id, "Alice", at_bob.public_key_hex, receiver));
    CHECK(sender.chat_id == receiver.chat_id && sender.send_chain_key == receiver.recv_chain_key);

    MeshPacket message;
    message.kind = PacketKind::PrivateChat;
    message.encrypted = true;
    message.sender_id = alice.device_id;
    message.target_id = bob.device_id;
    message.chat_id = sender.chat_id;
    const auto send = [&](const std::string &text) {
        message.msg_id = cryptoGenerateNonceHex(8);
        return cryptoRatchetEncrypt(sender, text, message.nonce_hex, message.payload,
                                    message.auth_hex, message.message_number) && transfer(message, at_bob);
    };

    std::string plain;
    const auto initial_receiver = receiver;
    CHECK(send("first"));
    CHECK(at_bob.message_number == 0 && at_bob.chat_id == receiver.chat_id);
    CHECK(decrypt(receiver, at_bob, plain) && plain == "first");
    const auto after_first = receiver;
    CHECK(!decrypt(receiver, at_bob, plain) && same_receiver(receiver, after_first));

    // Skip 32 valid transmissions. A corrupted packet at the boundary cannot consume a key.
    for (int i = 0; i < 32; ++i) {
        CHECK(send("lost"));
    }
    CHECK(send("recover"));
    CHECK(at_bob.message_number == 33);
    auto damaged = at_bob;
    damaged.auth_hex[0] = damaged.auth_hex[0] == 'A' ? 'B' : 'A';
    CHECK(!decrypt(receiver, damaged, plain) && same_receiver(receiver, after_first));
    const auto boundary = at_bob;

    // A valid packet one step beyond the bound is rejected until the gap narrows.
    CHECK(send("next"));
    CHECK(!decrypt(receiver, at_bob, plain) && same_receiver(receiver, after_first));
    CHECK(decrypt(receiver, boundary, plain) && plain == "recover");
    CHECK(decrypt(receiver, at_bob, plain) && plain == "next");
    CHECK(receiver.recv_msg_no == sender.send_msg_no && receiver.recv_chain_key == sender.send_chain_key);
    CHECK(!decrypt(receiver, boundary, plain));

    // Simulate a pre-upgrade sender that consumed hundreds of keys before
    // the first valid frame reached its peer.
    for (const uint32_t gap : {76U, 850U, 1024U, 1025U}) {
        while (sender.send_msg_no < gap) {
            CHECK(send("not transmitted"));
        }
        CHECK(send("first valid frame"));
        auto legacy = initial_receiver;
        CHECK(at_bob.message_number == gap);
        auto invalid = at_bob;
        invalid.auth_hex[0] = invalid.auth_hex[0] == 'A' ? 'B' : 'A';
        CHECK(!decrypt(legacy, invalid, plain) && same_receiver(legacy, initial_receiver));
        if (gap > 1024U) {
            CHECK(!decrypt(legacy, at_bob, plain) && same_receiver(legacy, initial_receiver));
        } else {
            CHECK(decrypt(legacy, at_bob, plain) && plain == "first valid frame");
            CHECK(legacy.recv_msg_no == sender.send_msg_no && legacy.recv_chain_key == sender.send_chain_key);
            CHECK(!decrypt(legacy, at_bob, plain));
        }
    }
    return 0;
}
