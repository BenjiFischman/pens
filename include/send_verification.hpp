#ifndef SEND_VERIFICATION_HPP
#define SEND_VERIFICATION_HPP

#include <map>
#include <string>

namespace Pens {

/**
 * @brief One-shot "send a verification code" mode, used by the middle layer.
 *
 *   pens --send-verification --to user@example.com
 *
 * Settings come from command-line flags or, preferably, environment
 * variables, which other processes cannot read from the process list:
 *
 *   --smtp-server   PENS_SMTP_SERVER     (default smtp.gmail.com)
 *   --smtp-port     PENS_SMTP_PORT       (default 587; 465 = implicit TLS)
 *   --smtp-username PENS_SMTP_USERNAME
 *   --smtp-password PENS_SMTP_PASSWORD
 *   --from          PENS_SMTP_FROM       (default: the username)
 *   --to            recipient
 *   --code          PENS_VERIFICATION_CODE (6 digits)
 *
 * Always uses TLS with certificate verification.
 */
struct SendVerificationOptions {
    std::string smtpServer = "smtp.gmail.com";
    int smtpPort = 587;
    std::string smtpUsername;
    std::string smtpPassword;
    std::string from;
    std::string to;
    std::string code;
};

// Exit codes, so callers can tell a bad request from a delivery problem.
enum SendVerificationExit {
    SEND_OK = 0,
    SEND_INVALID_INPUT = 2,
    SEND_CONNECT_FAILED = 3,
    SEND_AUTH_FAILED = 4,
    SEND_DELIVERY_FAILED = 5,
};

bool isSendVerificationMode(int argc, char* argv[]);

// Builds options from flags, falling back to `env` (normally the process
// environment). Returns an error message, or "" when the options are valid.
std::string parseSendVerificationOptions(int argc, char* argv[],
                                         const std::map<std::string, std::string>& env,
                                         SendVerificationOptions& options);

// A plain addr-spec: one '@', no whitespace, angle brackets or line breaks
// (which would let a caller inject SMTP commands or headers).
bool isValidEmailAddress(const std::string& address);

int runSendVerification(int argc, char* argv[]);

} // namespace Pens

#endif // SEND_VERIFICATION_HPP
