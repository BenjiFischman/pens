/**
 * Unit Tests for the --send-verification mode and SMTP reply handling
 */

#include "catch.hpp"
#include "../include/send_verification.hpp"
#include "../include/smtp_client.hpp"
#include <map>
#include <string>
#include <vector>

using namespace Pens;

namespace {
// Holds argv storage for a test call.
struct Args {
    std::vector<std::string> values;
    std::vector<char*> pointers;
    explicit Args(std::vector<std::string> v) : values(std::move(v)) {
        values.insert(values.begin(), "pens");
        for (auto& value : values) pointers.push_back(&value[0]);
        pointers.push_back(nullptr);
    }
    int argc() const { return static_cast<int>(values.size()); }
    char** argv() { return pointers.data(); }
};

const std::map<std::string, std::string> credentials = {
    {"PENS_SMTP_USERNAME", "sender@example.com"},
    {"PENS_SMTP_PASSWORD", "app-password"},
};
} // namespace

TEST_CASE("SMTP replies are read whole", "[smtp][reply]") {
    SECTION("Single-line reply") {
        std::string buffer = "220 smtp.example.com ESMTP\r\n";
        REQUIRE(SmtpClient::takeReply(buffer) == 220);
        REQUIRE(buffer.empty());
    }

    SECTION("Multi-line reply is one reply") {
        std::string buffer = "250-smtp.example.com\r\n250-STARTTLS\r\n250 AUTH LOGIN\r\n";
        std::string reply;
        REQUIRE(SmtpClient::takeReply(buffer, &reply) == 250);
        REQUIRE(reply.find("AUTH LOGIN") != std::string::npos);
        REQUIRE(buffer.empty());
    }

    SECTION("Partial reply waits for more data") {
        std::string buffer = "250-smtp.example.com\r\n250-STARTTLS\r\n";
        REQUIRE(SmtpClient::takeReply(buffer) == -1);
        buffer += "250 AUTH LOGIN\r\n";
        REQUIRE(SmtpClient::takeReply(buffer) == 250);
    }

    SECTION("Line split mid-way waits for its end") {
        std::string buffer = "334 VXNlcm";
        REQUIRE(SmtpClient::takeReply(buffer) == -1);
        buffer += "5hbWU6\r\n";
        REQUIRE(SmtpClient::takeReply(buffer) == 334);
    }

    SECTION("Two replies in one read are taken one at a time") {
        std::string buffer = "250 OK\r\n354 Go ahead\r\n";
        REQUIRE(SmtpClient::takeReply(buffer) == 250);
        REQUIRE(SmtpClient::takeReply(buffer) == 354);
        REQUIRE(buffer.empty());
    }

    SECTION("Malformed reply is reported, not waited on") {
        std::string buffer = "abc oops\r\n";
        REQUIRE(SmtpClient::takeReply(buffer) == 0);
    }
}

TEST_CASE("DATA section is dot-stuffed with CRLF endings", "[smtp][data]") {
    REQUIRE(SmtpClient::dotStuff("a\nb") == "a\r\nb");
    REQUIRE(SmtpClient::dotStuff("a\r\nb") == "a\r\nb");
    REQUIRE(SmtpClient::dotStuff(".hidden\n.\nend") == "..hidden\r\n..\r\nend");
    REQUIRE(SmtpClient::dotStuff("mid.dle") == "mid.dle");
}

TEST_CASE("Email address validation", "[send-verification]") {
    REQUIRE(isValidEmailAddress("user@example.com"));
    REQUIRE(isValidEmailAddress("first.last+tag@sub.example.co.uk"));

    REQUIRE_FALSE(isValidEmailAddress(""));
    REQUIRE_FALSE(isValidEmailAddress("no-at-sign.example.com"));
    REQUIRE_FALSE(isValidEmailAddress("two@@example.com"));
    REQUIRE_FALSE(isValidEmailAddress("user@localhost"));
    REQUIRE_FALSE(isValidEmailAddress("user@example.com>\r\nRCPT TO:<victim@example.com"));
    REQUIRE_FALSE(isValidEmailAddress("user@example.com\nBcc: victim@example.com"));
    REQUIRE_FALSE(isValidEmailAddress("Name <user@example.com>"));
}

TEST_CASE("Send-verification options", "[send-verification]") {
    SECTION("Mode is detected from the flag") {
        Args args({"--send-verification", "--to", "a@example.com"});
        REQUIRE(isSendVerificationMode(args.argc(), args.argv()));
        Args monitor({"-u", "a@example.com"});
        REQUIRE_FALSE(isSendVerificationMode(monitor.argc(), monitor.argv()));
    }

    SECTION("Secrets come from the environment, recipient from flags") {
        Args args({"--send-verification", "--to", "user@example.com", "--code", "123456"});
        SendVerificationOptions options;
        REQUIRE(parseSendVerificationOptions(args.argc(), args.argv(), credentials, options) == "");
        REQUIRE(options.smtpServer == "smtp.gmail.com");
        REQUIRE(options.smtpPort == 587);
        REQUIRE(options.smtpUsername == "sender@example.com");
        REQUIRE(options.to == "user@example.com");
    }

    SECTION("Code can come from the environment") {
        auto env = credentials;
        env["PENS_VERIFICATION_CODE"] = "654321";
        env["PENS_SMTP_PORT"] = "465";
        Args args({"--send-verification", "--to", "user@example.com"});
        SendVerificationOptions options;
        REQUIRE(parseSendVerificationOptions(args.argc(), args.argv(), env, options) == "");
        REQUIRE(options.code == "654321");
        REQUIRE(options.smtpPort == 465);
    }

    SECTION("Flags used by the middle layer are accepted") {
        Args args({"--send-verification", "--smtp-server", "smtp.office365.com", "--smtp-port", "587",
                   "--smtp-username", "u@example.com", "--smtp-password", "p",
                   "--to", "user@example.com", "--code", "000123"});
        SendVerificationOptions options;
        REQUIRE(parseSendVerificationOptions(args.argc(), args.argv(), {}, options) == "");
        REQUIRE(options.smtpServer == "smtp.office365.com");
    }

    SECTION("Invalid input is rejected with a reason") {
        SendVerificationOptions options;
        Args noCreds({"--send-verification", "--to", "user@example.com", "--code", "123456"});
        REQUIRE(parseSendVerificationOptions(noCreds.argc(), noCreds.argv(), {}, options).find("password") != std::string::npos);

        Args badCode({"--send-verification", "--to", "user@example.com", "--code", "12345"});
        REQUIRE(parseSendVerificationOptions(badCode.argc(), badCode.argv(), credentials, options).find("6 digits") != std::string::npos);

        Args badTo({"--send-verification", "--to", "user@example.com\r\nDATA", "--code", "123456"});
        REQUIRE(parseSendVerificationOptions(badTo.argc(), badTo.argv(), credentials, options) == "Invalid recipient address");

        Args badPort({"--send-verification", "--to", "user@example.com", "--code", "123456", "--smtp-port", "99999"});
        REQUIRE(parseSendVerificationOptions(badPort.argc(), badPort.argv(), credentials, options).find("port") != std::string::npos);

        Args unknown({"--send-verification", "--bcc", "x@example.com"});
        REQUIRE(parseSendVerificationOptions(unknown.argc(), unknown.argv(), credentials, options).find("Unknown option") != std::string::npos);

        Args dangling({"--send-verification", "--to"});
        REQUIRE(parseSendVerificationOptions(dangling.argc(), dangling.argv(), credentials, options).find("Missing value") != std::string::npos);
    }
}
