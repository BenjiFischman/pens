#include "send_verification.hpp"
#include "smtp_client.hpp"
#include "verification_code.hpp"
#include "logger.hpp"
#include <cstdlib>
#include <cstring>

extern char** environ;

namespace Pens {

bool isSendVerificationMode(int argc, char* argv[]) {
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--send-verification") == 0) {
            return true;
        }
    }
    return false;
}

bool isValidEmailAddress(const std::string& address) {
    if (address.empty() || address.size() > 254) {
        return false;
    }
    size_t at = address.find('@');
    if (at == std::string::npos || at == 0 || at == address.size() - 1 ||
        address.find('@', at + 1) != std::string::npos) {
        return false;
    }
    for (unsigned char c : address) {
        if (c <= ' ' || c == '<' || c == '>' || c == '(' || c == ')' ||
            c == ',' || c == ';' || c == ':' || c == '\\' || c == '"' || c == 127) {
            return false;
        }
    }
    return address.find('.', at) != std::string::npos;
}

std::string parseSendVerificationOptions(int argc, char* argv[],
                                         const std::map<std::string, std::string>& env,
                                         SendVerificationOptions& options) {
    auto fromEnv = [&env](const char* name, std::string& target) {
        auto it = env.find(name);
        if (it != env.end() && !it->second.empty()) {
            target = it->second;
        }
    };
    std::string port;
    fromEnv("PENS_SMTP_SERVER", options.smtpServer);
    fromEnv("PENS_SMTP_PORT", port);
    fromEnv("PENS_SMTP_USERNAME", options.smtpUsername);
    fromEnv("PENS_SMTP_PASSWORD", options.smtpPassword);
    fromEnv("PENS_SMTP_FROM", options.from);
    fromEnv("PENS_VERIFICATION_CODE", options.code);

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--send-verification") {
            continue;
        }
        if (i + 1 >= argc) {
            return "Missing value for " + arg;
        }
        std::string value = argv[++i];
        if (arg == "--smtp-server") options.smtpServer = value;
        else if (arg == "--smtp-port") port = value;
        else if (arg == "--smtp-username") options.smtpUsername = value;
        else if (arg == "--smtp-password") options.smtpPassword = value;
        else if (arg == "--from") options.from = value;
        else if (arg == "--to") options.to = value;
        else if (arg == "--code") options.code = value;
        else return "Unknown option " + arg;
    }

    if (!port.empty()) {
        char* end = nullptr;
        long parsed = std::strtol(port.c_str(), &end, 10);
        if (*end != '\0' || parsed < 1 || parsed > 65535) {
            return "Invalid SMTP port: " + port;
        }
        options.smtpPort = static_cast<int>(parsed);
    }
    if (options.smtpUsername.empty() || options.smtpPassword.empty()) {
        return "SMTP username and password are required (PENS_SMTP_USERNAME, PENS_SMTP_PASSWORD)";
    }
    if (!isValidEmailAddress(options.to)) {
        return "Invalid recipient address";
    }
    if (!options.from.empty() && !isValidEmailAddress(options.from)) {
        return "Invalid sender address";
    }
    VerificationCodeGenerator codes;
    if (!codes.validate(options.code)) {
        return "Verification code must be 6 digits";
    }
    return "";
}

int runSendVerification(int argc, char* argv[]) {
    std::map<std::string, std::string> env;
    for (char** e = environ; *e; e++) {
        std::string entry = *e;
        size_t eq = entry.find('=');
        if (eq != std::string::npos) {
            env[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
    }

    SendVerificationOptions options;
    std::string error = parseSendVerificationOptions(argc, argv, env, options);
    if (!error.empty()) {
        LOG_ERROR(error);
        return SEND_INVALID_INPUT;
    }

    SmtpClient client(options.smtpServer, options.smtpPort, true);
    if (!options.from.empty()) {
        client.setFromAddress(options.from);
    }
    if (!client.connect()) {
        return SEND_CONNECT_FAILED;
    }
    if (!client.authenticate(options.smtpUsername, options.smtpPassword)) {
        client.disconnect();
        return SEND_AUTH_FAILED;
    }
    bool sent = client.sendVerificationCode(options.to, options.code);
    client.disconnect();
    return sent ? SEND_OK : SEND_DELIVERY_FAILED;
}

} // namespace Pens
