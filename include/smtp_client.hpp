#ifndef SMTP_CLIENT_HPP
#define SMTP_CLIENT_HPP

#include <string>
#include <memory>

namespace Pens {

/**
 * @brief SMTP Client for sending emails
 * 
 * Simple SMTP client for sending verification code emails
 */
class SmtpClient {
public:
    SmtpClient(const std::string& server, int port, bool useSsl = true);
    ~SmtpClient();
    
    // Connection management
    bool connect();
    bool authenticate(const std::string& username, const std::string& password);
    bool authenticateOAuth(const std::string& username, const std::string& accessToken);
    bool disconnect();
    bool isConnected() const;
    
    // Email sending
    bool sendEmail(const std::string& from,
                   const std::string& to,
                   const std::string& subject,
                   const std::string& body);
    
    bool sendVerificationCode(const std::string& to,
                             const std::string& code);
    
    std::string getConnectionStatus() const;

    // Sender address for sendVerificationCode; defaults to the login username.
    void setFromAddress(const std::string& from);

    /**
     * Takes one complete reply off the front of `buffer` and returns its code,
     * or -1 if `buffer` does not yet hold a complete reply. Multi-line replies
     * ("250-...\r\n250 ...\r\n") are returned whole through `reply`.
     */
    static int takeReply(std::string& buffer, std::string* reply = nullptr);

    // CRLF line endings plus RFC 5321 dot-stuffing for the DATA section.
    static std::string dotStuff(const std::string& message);
    
private:
    struct SmtpConnection;
    std::unique_ptr<SmtpConnection> connection_;
    
    std::string server_;
    int port_;
    bool useSsl_;
    bool connected_;
    bool authenticated_;
    std::string username_;
    std::string from_;
    std::string readBuffer_;  // bytes received but not yet consumed as a reply
    
    // Helper methods
    bool startTls();
    std::string sendCommand(const std::string& command);
    bool readResponse(int expectedCode = 250);
    std::string formatEmail(const std::string& from,
                           const std::string& to,
                           const std::string& subject,
                           const std::string& body);
};

} // namespace Pens

#endif // SMTP_CLIENT_HPP

