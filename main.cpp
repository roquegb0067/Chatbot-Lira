#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <nlohmann/json.hpp>
#include <portaudio.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #pragma comment(lib, "ws2_32.lib")
#else
  #include <arpa/inet.h>
  #include <sys/socket.h>
  #include <unistd.h>
#endif

using json = namespace nlohmann; // ajuste abaixo se preferir nlohmann::json

namespace {

constexpr const char* MODEL_NAME = "gemini-3.8-live";
constexpr int INPUT_RATE = 16000;
constexpr int OUTPUT_RATE = 24000;
constexpr int CHUNK_SIZE = 1024;
constexpr int SILENCE_THRESHOLD = 600;
constexpr double SILENCE_SECONDS = 1.0;
constexpr const char* VIZ_IP = "127.0.0.1";
constexpr int VIZ_PORT = 5000;

// Base64 simples para PCM -> JSON
static const char B64_TABLE[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const uint8_t* data, size_t len) {
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t val = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) val |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) val |= static_cast<uint32_t>(data[i + 2]);

        out.push_back(B64_TABLE[(val >> 18) & 0x3F]);
        out.push_back(B64_TABLE[(val >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? B64_TABLE[(val >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? B64_TABLE[val & 0x3F] : '=');
    }
    return out;
}

std::vector<uint8_t> base64_decode(const std::string& in) {
    int T[256];
    for (int i = 0; i < 256; ++i) T[i] = -1;
    for (int i = 0; i < 64; ++i) T[static_cast<uint8_t>(B64_TABLE[i])] = i;

    std::vector<uint8_t> out;
    int val = 0, valb = -8;
    for (unsigned char c : in) {
        if (T[c] == -1) continue;
        val = (val << 6) + T[c];
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<uint8_t>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

class UdpVizSender {
public:
    UdpVizSender() {
#ifdef _WIN32
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#else
        sock_ = socket(AF_INET, SOCK_DGRAM, 0);
#endif
        std::memset(&addr_, 0, sizeof(addr_));
        addr_.sin_family = AF_INET;
        addr_.sin_port = htons(VIZ_PORT);
        inet_pton(AF_INET, VIZ_IP, &addr_.sin_addr);
    }

    ~UdpVizSender() {
#ifdef _WIN32
        if (sock_ != INVALID_SOCKET) closesocket(sock_);
        WSACleanup();
#else
        if (sock_ >= 0) close(sock_);
#endif
    }

    void send_rms(const uint8_t* pcm_bytes, size_t byte_len) {
        if (byte_len < 2) return;
        const size_t n = byte_len / 2;
        const auto* samples = reinterpret_cast<const int16_t*>(pcm_bytes);

        double sum_sq = 0.0;
        for (size_t i = 0; i < n; ++i) {
            float s = static_cast<float>(samples[i]) / 32768.0f;
            sum_sq += static_cast<double>(s) * static_cast<double>(s);
        }
        float volume = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(n)));

#ifdef _WIN32
        sendto(sock_, reinterpret_cast<const char*>(&volume), sizeof(volume), 0,
               reinterpret_cast<sockaddr*>(&addr_), sizeof(addr_));
#else
        sendto(sock_, &volume, sizeof(volume), 0,
               reinterpret_cast<sockaddr*>(&addr_), sizeof(addr_));
#endif
    }

private:
#ifdef _WIN32
    SOCKET sock_ = INVALID_SOCKET;
#else
    int sock_ = -1;
#endif
    sockaddr_in addr_{};
};

} // namespace

int main() {
    const char* api_key_env = std::getenv("GEMINI_API_KEY");
    if (!api_key_env || std::string(api_key_env).empty()) {
        std::cerr << "A variavel GEMINI_API_KEY nao foi configurada!\n";
        return 1;
    }
    const std::string api_key(api_key_env);

    if (Pa_Initialize() != paNoError) {
        std::cerr << "Falha ao inicializar PortAudio.\n";
        return 1;
    }

    PaStream* speaker_stream = nullptr;
    PaError err = Pa_OpenDefaultStream(
        &speaker_stream,
        0,
        1,
        paInt16,
        OUTPUT_RATE,
        CHUNK_SIZE,
        nullptr,
        nullptr
    );
    if (err != paNoError || Pa_StartStream(speaker_stream) != paNoError) {
        std::cerr << "Falha ao abrir/iniciar stream de saida (speaker).\n";
        Pa_Terminate();
        return 1;
    }

    std::mutex speaker_mutex;
    UdpVizSender viz_sender;

    ix::initNetSystem();
    ix::WebSocket ws;

    const std::string ws_url =
        "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent?key=" +
        api_key;
    ws.setUrl(ws_url);

    std::atomic<bool> running{true};
    std::atomic<bool> setup_done{false};

    ws.setOnMessageCallback([&](const ix::WebSocketMessagePtr& msg) {
        if (msg->type == ix::WebSocketMessageType::Open) {
            std::cout << "Conectado ao Gemini Live!\n";

            nlohmann::json setup_message = {
                {"setup", {
                    {"model", std::string("models/") + MODEL_NAME},
                    {"generationConfig", {
                        {"responseModalities", nlohmann::json::array({"AUDIO"})}
                    }},
                    {"systemInstruction", {
                        {"parts", nlohmann::json::array({
                            {{"text", "Nome: Roox Desenvolvida por: Roque Gabriel Stack: API em Python, interface visual em C++"}}
                        })}
                    }}
                }}
            };
            ws.send(setup_message.dump());
        } else if (msg->type == ix::WebSocketMessageType::Message) {
            try {
                auto response = nlohmann::json::parse(msg->str);

                if (response.contains("error")) {
                    std::cerr << "Erro do Gemini: " << response["error"].dump() << "\n";
                    running = false;
                    return;
                }

                if (response.contains("setupComplete")) {
                    std::cout << "Setup concluido com sucesso!\n";
                    setup_done = true;
                    return;
                }

                if (response.contains("serverContent")) {
                    const auto& sc = response["serverContent"];
                    if (sc.contains("modelTurn") && sc["modelTurn"].contains("parts")) {
                        for (const auto& part : sc["modelTurn"]["parts"]) {
                            if (part.contains("inlineData")) {
                                const auto& inline_data = part["inlineData"];
                                std::string mime = inline_data.value("mimeType", "");
                                if (mime.rfind("audio/pcm", 0) == 0 && inline_data.contains("data")) {
                                    auto audio_bytes = base64_decode(inline_data["data"].get<std::string>());
                                    viz_sender.send_rms(audio_bytes.data(), audio_bytes.size());

                                    std::lock_guard<std::mutex> lock(speaker_mutex);
                                    Pa_WriteStream(
                                        speaker_stream,
                                        audio_bytes.data(),
                                        static_cast<unsigned long>(audio_bytes.size() / sizeof(int16_t))
                                    );
                                }
                            }
                        }
                    }

                    if (sc.value("turnComplete", false)) {
                        std::cout << "Gemini terminou de responder. Pode falar novamente!\n\n";
                    }
                }
            } catch (const std::exception& ex) {
                std::cerr << "Erro ao processar JSON: " << ex.what() << "\n";
            }
        } else if (msg->type == ix::WebSocketMessageType::Error) {
            std::cerr << "Erro WebSocket: " << msg->errorInfo.reason << "\n";
            running = false;
        } else if (msg->type == ix::WebSocketMessageType::Close) {
            std::cout << "Conexao encerrada.\n";
            running = false;
        }
    });

    ws.start();

    // Aguarda setupComplete (até ~10s)
    for (int i = 0; i < 100 && !setup_done && running; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    // Thread de captura do microfone + VAD por silêncio
    std::thread mic_thread([&]() {
        PaStream* mic_stream = nullptr;
        if (Pa_OpenDefaultStream(&mic_stream, 1, 0, paInt16, INPUT_RATE, CHUNK_SIZE, nullptr, nullptr) != paNoError ||
            Pa_StartStream(mic_stream) != paNoError) {
            std::cerr << "Falha ao abrir microfone.\n";
            running = false;
            return;
        }

        std::cout << "\nMicrofone ativo! Pode falar...\n";

        bool user_is_speaking = false;
        int silence_chunks = 0;
        const int max_silence_chunks = static_cast<int>((static_cast<double>(INPUT_RATE) / CHUNK_SIZE) * SILENCE_SECONDS);

        std::vector<int16_t> buffer(CHUNK_SIZE);

        while (running) {
            PaError r = Pa_ReadStream(mic_stream, buffer.data(), CHUNK_SIZE);
            if (r != paNoError) continue;

            int peak = 0;
            for (int16_t s : buffer) {
                int abs_s = std::abs(static_cast<int>(s));
                if (abs_s > peak) peak = abs_s;
            }

            if (peak > SILENCE_THRESHOLD) {
                if (!user_is_speaking) {
                    std::cout << "Voz detectada...\n";
                    user_is_speaking = true;
                }
                silence_chunks = 0;
            }

            if (user_is_speaking) {
                const auto* raw = reinterpret_cast<const uint8_t*>(buffer.data());
                std::string encoded = base64_encode(raw, buffer.size() * sizeof(int16_t));

                nlohmann::json audio_message = {
                    {"realtimeInput", {
                        {"audio", {
                            {"data", encoded},
                            {"mimeType", "audio/pcm;rate=16000"}
                        }}
                    }}
                };
                ws.send(audio_message.dump());

                if (peak <= SILENCE_THRESHOLD) {
                    ++silence_chunks;
                }

                if (silence_chunks >= max_silence_chunks) {
                    std::cout << "Fim da fala -> audioStreamEnd\n";
                    nlohmann::json end_msg = {
                        {"realtimeInput", {
                            {"audioStreamEnd", true}
                        }}
                    };
                    ws.send(end_msg.dump());
                    user_is_speaking = false;
                    silence_chunks = 0;
                }
            }
        }

        Pa_StopStream(mic_stream);
        Pa_CloseStream(mic_stream);
    });

    // Loop principal simples aguardando Ctrl+C ou encerramento
    std::cin.get();
    running = false;

    if (mic_thread.joinable()) mic_thread.join();
    ws.stop();

    {
        std::lock_guard<std::mutex> lock(speaker_mutex);
        Pa_StopStream(speaker_stream);
        Pa_CloseStream(speaker_stream);
    }
    Pa_Terminate();
    ix::uninitNetSystem();
    return 0;
}