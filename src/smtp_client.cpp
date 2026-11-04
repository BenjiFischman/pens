#include "smtp_client.hpp"
#include "oauth_helper.hpp"
#include "logger.hpp"
#include <iostream>
#include <sstream>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <sys/time.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/buffer.h>
#include <ctime>
#include <random>
#include <openssl/x509v3.h>

namespace Pens {

// Base64 encoding helper function
static std::string base64Encode(const std::string& input) {
    BIO* bio = BIO_new(BIO_s_mem());
    BIO* b64 = BIO_new(BIO_f_base64());
    BIO_set_flags(b64, BIO_FLAGS_BASE64_NO_NL);
    bio = BIO_push(b64, bio);
    
    BIO_write(bio, input.c_str(), input.length());
    BIO_flush(bio);
    
    BUF_MEM* bufferPtr;
    BIO_get_mem_ptr(bio, &bufferPtr);
    
    std::string result(bufferPtr->data, bufferPtr->length);
    BIO_free_all(bio);
    
    return result;
}

// Internal connection structure
struct SmtpClient::SmtpConnection {
    int socket;
    SSL* ssl;
    SSL_CTX* sslContext;
    
    SmtpConnection() : socket(-1), ssl(nullptr), sslContext(nullptr) {}
    
    ~SmtpConnection() {
        if (ssl) {
            SSL_shutdown(ssl);
            SSL_free(ssl);
        }
        if (sslContext) {
            SSL_CTX_free(sslContext);
        }
        if (socket >= 0) {
            close(socket);
        }
    }
};

SmtpClient::SmtpClient(const std::string& server, int port, bool useSsl)
    : connection_(std::make_unique<SmtpConnection>()),
      server_(server),
      port_(port),
      useSsl_(useSsl),
      connected_(false),
      authenticated_(false),
      username_("") {
    
    LOG_INFO("PENS SMTP Client initialized for server: " + server);
}

SmtpClient::~SmtpClient() {
    if (connected_) {
        disconnect();
    }
}

bool SmtpClient::connect() {
    LOG_INFO("Attempting to connect to SMTP " + server_ + ":" + std::to_string(port_));
    
    // Resolve hostname
    struct hostent* host = gethostbyname(server_.c_str());
    if (!host) {
        LOG_ERROR("Failed to resolve hostname: " + server_);
        return false;
    }
    
    // Create socket
    connection_->socket = socket(AF_INET, SOCK_STREAM, 0);
    if (connection_->socket < 0) {
        LOG_ERROR("Failed to create socket");
        return false;
    }
    
    // Connect
    struct sockaddr_in serverAddr;
    std::memset(&serverAddr, 0, sizeof(serverAddr));
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_port = htons(port_);
    std::memcpy(&serverAddr.sin_addr, host->h_addr_list[0], host->h_length);
    
    // Bound every read and write so a stalled server cannot hang the caller.
    struct timeval timeout;
    timeout.tv_sec = 20;
    timeout.tv_usec = 0;
    setsockopt(connection_->socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(connection_->socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    if (::connect(connection_->socket, (struct sockaddr*)&serverAddr, sizeof(serverAddr)) < 0) {
        LOG_ERROR("Failed to connect to SMTP server");
        close(connection_->socket);
        connection_->socket = -1;
        return false;
    }
    
    // Port 465 is implicit TLS: the handshake comes before the greeting.
    bool implicitTls = useSsl_ && port_ == 465;
    if (implicitTls && !startTls()) {
        return false;
    }

    // Read welcome message
    if (!readResponse(220)) {
        LOG_ERROR("SMTP server did not send welcome message");
        return false;
    }
    
    // Say EHLO
    std::string ehlo = "EHLO localhost\r\n";
    sendCommand(ehlo);
    if (!readResponse(250)) {
        LOG_ERROR("EHLO command failed");
        return false;
    }
    
    // Other ports upgrade the plain connection with STARTTLS.
    if (useSsl_ && !implicitTls) {
        sendCommand("STARTTLS\r\n");
        if (!readResponse(220)) {
            LOG_ERROR("STARTTLS command failed");
            return false;
        }
        
        if (!startTls()) {
            return false;
        }
        
        // Re-send EHLO after STARTTLS
        sendCommand("EHLO localhost\r\n");
        if (!readResponse(250)) {
            LOG_ERROR("EHLO after STARTTLS failed");
            return false;
        }
    }
    
    connected_ = true;
    LOG_INFO("Successfully connected to SMTP server");
    
    return true;
}

bool SmtpClient::startTls() {
    connection_->sslContext = SSL_CTX_new(TLS_client_method());
    if (!connection_->sslContext) {
        LOG_ERROR("Failed to create SSL context");
        return false;
    }

    // Verify the server certificate against the system trust store (or the
    // bundle named by SSL_CERT_FILE) and check it was issued for server_.
    SSL_CTX_set_default_verify_paths(connection_->sslContext);
    SSL_CTX_set_verify(connection_->sslContext, SSL_VERIFY_PEER, nullptr);

    connection_->ssl = SSL_new(connection_->sslContext);
    SSL_set_fd(connection_->ssl, connection_->socket);
    SSL_set_tlsext_host_name(connection_->ssl, server_.c_str());
    SSL_set1_host(connection_->ssl, server_.c_str());

    // Anything buffered before the handshake belongs to the plain session.
    readBuffer_.clear();

    if (SSL_connect(connection_->ssl) != 1) {
        long verifyResult = SSL_get_verify_result(connection_->ssl);
        if (verifyResult != X509_V_OK) {
            LOG_ERROR(std::string("TLS certificate verification failed: ") +
                      X509_verify_cert_error_string(verifyResult));
        } else {
            LOG_ERROR("SSL handshake failed");
        }
        return false;
    }

    LOG_INFO("TLS connection established");
    return true;
}

bool SmtpClient::authenticate(const std::string& username, const std::string& password) {
    if (!connected_) {
        LOG_ERROR("Cannot authenticate: not connected");
        return false;
    }
    
    LOG_INFO("Authenticating as: " + username);
    username_ = username;
    
    // AUTH LOGIN
    sendCommand("AUTH LOGIN\r\n");
    if (!readResponse(334)) {
        LOG_ERROR("AUTH LOGIN command failed");
        return false;
    }
    
    // Send base64 encoded username
    std::string encodedUsername = base64Encode(username);
    sendCommand(encodedUsername + "\r\n");
    if (!readResponse(334)) {
        LOG_ERROR("Username authentication failed");
        return false;
    }
    
    // Send base64 encoded password
    std::string encodedPassword = base64Encode(password);
    sendCommand(encodedPassword + "\r\n");
    if (!readResponse(235)) {
        LOG_ERROR("Password authentication failed");
        return false;
    }
    
    authenticated_ = true;
    LOG_INFO("SMTP authentication successful");
    
    return true;
}

bool SmtpClient::authenticateOAuth(const std::string& username, const std::string& accessToken) {
    if (!connected_) {
        LOG_ERROR("Cannot authenticate: not connected");
        return false;
    }
    
    LOG_INFO("Authenticating with OAuth 2.0 as: " + username);
    username_ = username;
    
    // Generate XOAUTH2 authentication string
    std::string xoauth2String = OAuthHelper::generateXOAuth2String(username, accessToken);
    
    // AUTH XOAUTH2
    sendCommand("AUTH XOAUTH2 " + xoauth2String + "\r\n");
    if (!readResponse(235)) {
        LOG_ERROR("OAuth authentication failed");
        LOG_ERROR("This may be due to:");
        LOG_ERROR("  - Invalid or expired access token");
        LOG_ERROR("  - Insufficient permissions/scopes");
        LOG_ERROR("  - OAuth not enabled on the server");
        return false;
    }
    
    authenticated_ = true;
    LOG_INFO("SMTP OAuth authentication successful");
    
    return true;
}

bool SmtpClient::disconnect() {
    if (!connected_) {
        return true;
    }
    
    if (authenticated_) {
        sendCommand("QUIT\r\n");
        readResponse(221);
    }
    
    connection_.reset(new SmtpConnection());
    connected_ = false;
    authenticated_ = false;
    
    LOG_INFO("Disconnected from SMTP server");
    
    return true;
}

bool SmtpClient::isConnected() const {
    return connected_ && authenticated_;
}

bool SmtpClient::sendEmail(const std::string& from,
                          const std::string& to,
                          const std::string& subject,
                          const std::string& body) {
    if (!authenticated_) {
        LOG_ERROR("Cannot send email: not authenticated");
        return false;
    }
    
    LOG_INFO("Sending email to: " + to);
    
    // MAIL FROM
    sendCommand("MAIL FROM:<" + from + ">\r\n");
    if (!readResponse(250)) {
        LOG_ERROR("MAIL FROM command failed");
        return false;
    }
    
    // RCPT TO
    sendCommand("RCPT TO:<" + to + ">\r\n");
    if (!readResponse(250)) {
        LOG_ERROR("RCPT TO command failed");
        return false;
    }
    
    // DATA
    sendCommand("DATA\r\n");
    if (!readResponse(354)) {
        LOG_ERROR("DATA command failed");
        return false;
    }
    
    // Send email content, then the end-of-data marker
    std::string email = dotStuff(formatEmail(from, to, subject, body));
    sendCommand(email);
    sendCommand("\r\n.\r\n");
    if (!readResponse(250)) {
        LOG_ERROR("Email data transmission failed");
        return false;
    }
    
    LOG_INFO("Email sent successfully to: " + to);
    
    return true;
}

bool SmtpClient::sendVerificationCode(const std::string& to, const std::string& code) {
    std::ostringstream body;
    body << "Your verification code is: " << code << "\n\n";
    body << "This code will expire in 10 minutes.\n\n";
    body << "If you did not request this code, please ignore this email.\n\n";
    body << "Best regards,\n";
    body << "Velivolant Team";
    
    return sendEmail(from_.empty() ? username_ : from_, to, "Your Verification Code - Velivolant", body.str());
}

std::string SmtpClient::getConnectionStatus() const {
    if (connected_ && authenticated_) {
        return "Connected and authenticated to " + server_;
    } else if (connected_) {
        return "Connected but not authenticated";
    }
    return "Not connected";
}

std::string SmtpClient::sendCommand(const std::string& command) {
    // connect() sends EHLO/STARTTLS before connected_ is set, so check the socket.
    if (!connection_ || connection_->socket < 0) {
        return "";
    }
    
    // Write the whole command; a single write may be partial.
    size_t sent = 0;
    while (sent < command.length()) {
        int n;
        if (connection_->ssl) {
            n = SSL_write(connection_->ssl, command.data() + sent, command.length() - sent);
        } else {
            n = send(connection_->socket, command.data() + sent, command.length() - sent, 0);
        }
        if (n <= 0) {
            LOG_ERROR("Failed to write to SMTP server");
            break;
        }
        sent += n;
    }
    
    return "";
}

int SmtpClient::takeReply(std::string& buffer, std::string* reply) {
    // A reply is one or more CRLF-terminated lines; every line but the last
    // has a '-' after the code ("250-SIZE"), the last a space ("250 OK").
    size_t start = 0;
    while (true) {
        size_t end = buffer.find("\r\n", start);
        if (end == std::string::npos) {
            return -1;
        }
        std::string line = buffer.substr(start, end - start);
        start = end + 2;
        if (line.length() >= 3 && (line.length() == 3 || line[3] == ' ')) {
            int code = -1;
            try {
                code = std::stoi(line.substr(0, 3));
            } catch (const std::exception&) {
                code = 0;  // malformed: report as unexpected, not "need more"
            }
            if (reply) {
                *reply = buffer.substr(0, start);
            }
            buffer.erase(0, start);
            return code;
        }
    }
}

bool SmtpClient::readResponse(int expectedCode) {
    std::string reply;
    int code;
    while ((code = takeReply(readBuffer_, &reply)) < 0) {
        char buffer[4096];
        int bytes;
        if (connection_->ssl) {
            bytes = SSL_read(connection_->ssl, buffer, sizeof(buffer));
        } else {
            bytes = recv(connection_->socket, buffer, sizeof(buffer), 0);
        }
        if (bytes <= 0) {
            LOG_ERROR("SMTP connection closed while waiting for a reply");
            return false;
        }
        readBuffer_.append(buffer, bytes);
    }
    
    LOG_DEBUG("SMTP response: " + reply);
    
    if (code != expectedCode) {
        LOG_ERROR("SMTP server replied " + reply.substr(0, reply.find("\r\n")) +
                  " (expected " + std::to_string(expectedCode) + ")");
        return false;
    }
    return true;
}

std::string SmtpClient::dotStuff(const std::string& message) {
    // Normalise line endings to CRLF and double any leading '.' (RFC 5321
    // 4.5.2) so a line of "." in the body cannot end the DATA section early.
    std::string out;
    out.reserve(message.size() + 16);
    bool lineStart = true;
    for (size_t i = 0; i < message.size(); i++) {
        char c = message[i];
        if (c == '\r' && i + 1 < message.size() && message[i + 1] == '\n') {
            continue;  // the '\n' that follows writes the CRLF
        }
        if (c == '\n') {
            out += "\r\n";
            lineStart = true;
            continue;
        }
        if (lineStart && c == '.') {
            out += '.';
        }
        out += c;
        lineStart = false;
    }
    return out;
}

void SmtpClient::setFromAddress(const std::string& from) {
    from_ = from;
}

std::string SmtpClient::formatEmail(const std::string& from,
                                   const std::string& to,
                                   const std::string& subject,
                                   const std::string& body) {
    std::ostringstream email;
    
    // Get current date/time
    std::time_t now = std::time(nullptr);
    char dateStr[100];
    std::strftime(dateStr, sizeof(dateStr), "%a, %d %b %Y %H:%M:%S %z", std::localtime(&now));
    
    email << "From: " << from << "\r\n";
    email << "To: " << to << "\r\n";
    email << "Subject: " << subject << "\r\n";
    email << "Date: " << dateStr << "\r\n";
    // Message-ID: many providers score mail without one as spam.
    std::string domain = from.find('@') != std::string::npos ? from.substr(from.find('@') + 1) : "localhost";
    email << "Message-ID: <" << now << "." << std::hex << std::random_device{}() << std::dec
          << "@" << domain << ">\r\n";
    email << "MIME-Version: 1.0\r\n";
    email << "Content-Type: text/plain; charset=UTF-8\r\n";
    email << "\r\n";
    email << body;
    
    return email.str();
}

} // namespace Pens

