#include "carla_ego_runtime/viss_server.hpp"

#include "carla_ego_runtime/viss_access.hpp"
#include "carla_ego_runtime/viss_assignment_control.hpp"
#include "vision_request_slots.hpp"

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket.hpp>

#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <boost/json.hpp>
#include <charconv>

namespace carla_ego_runtime {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ssl = asio::ssl;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

constexpr std::size_t kStrictMaximumRoleConnections = 4;

std::size_t RoleIndex(VissClientRole role) {
  return static_cast<std::size_t>(role);
}

bool OffersVissV3(std::string_view offered) {
  while (!offered.empty()) {
    const auto comma = offered.find(',');
    auto token = offered.substr(0, comma);
    const auto first = token.find_first_not_of(" \t");
    const auto last = token.find_last_not_of(" \t");
    if (first != std::string_view::npos &&
        token.substr(first, last - first + 1) == "VISSv3") {
      return true;
    }
    if (comma == std::string_view::npos) {
      break;
    }
    offered.remove_prefix(comma + 1);
  }
  return false;
}

} // namespace

class VissServer::Impl {
public:
  Impl(const LatestVssSignalStore &signal_store, VissServerConfig config)
      : signal_store_(signal_store), config_(std::move(config)),
        tls_context_(ssl::context::tls_server), acceptor_(io_context_) {
    if (config_.certificate_chain_file.empty() ||
        config_.private_key_file.empty()) {
      throw std::invalid_argument(
          "VISS TLS certificate chain and private key are required");
    }
    if (config_.max_clients == 0 ||
        config_.max_pending_messages_per_client == 0) {
      throw std::invalid_argument(
          "VISS server limits must be greater than zero");
    }
    if (config_.development_profile == config_.strict_client_authentication) {
      throw std::invalid_argument(
          "exactly one VISS development or strict profile is required");
    }
    if ((config_.vision_camera || config_.vision_context_read || config_.vision_assessment_publish) && !config_.strict_client_authentication) {
      throw std::invalid_argument("Vision camera requires the strict Source profile");
    }
    if ((config_.vision_context_read || config_.vision_assessment_publish) && !config_.vision_camera)
      throw std::invalid_argument("Vision exchange requires a selected camera Source");
    if (config_.development_profile) {
      if (config_.bind_address != "127.0.0.1" &&
          config_.bind_address != "::1") {
        throw std::invalid_argument(
            "development VISS profile may bind only to loopback");
      }
      return;
    }
    if (config_.client_trust_bundle_file.empty() ||
        config_.assignment_socket_file.empty() ||
        !config_.initial_assignment_generation.has_value() ||
        config_.engineering_dashboard_certificate_sha256.empty()) {
      throw std::invalid_argument(
          "strict VISS client trust and assignment state are required");
    }
    config_.max_clients = std::min(config_.max_clients, kStrictMaximumRoleConnections)
                         + (config_.vision_camera ? 1 : 0)
                         + (config_.vision_context_read ? 1 : 0)
                         + (config_.vision_assessment_publish ? 1 : 0);
    assignment_state_ = std::make_unique<VissAssignmentState>(
        *config_.initial_assignment_generation,
        config_.engineering_dashboard_certificate_sha256,
        config_.qualification_certificate_sha256);
    assignment_control_ = std::make_unique<VissAssignmentControl>(
        io_context_,
        VissAssignmentControlConfig{config_.assignment_socket_file},
        *assignment_state_, [this] { return LatestFrame(); },
        [this] { return ActiveRoleCounts(); },
        [this](VissAssignmentMutation mutation) {
          OnAssignmentMutation(mutation);
        },(config_.vision_camera && config_.vision_context_read && config_.vision_assessment_publish)
            ? VissAssignmentControl::ObservationProvider([this]{return config_.vision_camera->exchange()->Observation();})
            : VissAssignmentControl::ObservationProvider{},
          (config_.vision_camera && config_.vision_context_read && config_.vision_assessment_publish)
            ? VissAssignmentControl::ObservationProvider([this]{return config_.vision_camera->NativeDisplay();})
            : VissAssignmentControl::ObservationProvider{});
  }

  ~Impl() { Stop(); }

  void Start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true)) {
      throw std::logic_error("VISS server is already running");
    }

    try {
      tls_context_.set_options(ssl::context::default_workarounds |
                               ssl::context::no_sslv2 | ssl::context::no_sslv3 |
                               ssl::context::no_tlsv1 |
                               ssl::context::no_tlsv1_1);
      if (SSL_CTX_set_min_proto_version(tls_context_.native_handle(),
                                        TLS1_2_VERSION) != 1) {
        throw std::runtime_error("failed to require TLS 1.2 or newer");
      }
      tls_context_.use_certificate_chain_file(config_.certificate_chain_file);
      tls_context_.use_private_key_file(config_.private_key_file,
                                        ssl::context::pem);
      if (SSL_CTX_check_private_key(tls_context_.native_handle()) != 1) {
        throw std::runtime_error(
            "VISS TLS private key does not match the certificate");
      }
      if (config_.strict_client_authentication) {
        tls_context_.load_verify_file(config_.client_trust_bundle_file);
        tls_context_.set_verify_mode(ssl::verify_peer |
                                     ssl::verify_fail_if_no_peer_cert);
        if (SSL_CTX_set_purpose(tls_context_.native_handle(),
                                X509_PURPOSE_SSL_CLIENT) != 1) {
          throw std::runtime_error(
              "failed to require the TLS client-certificate purpose");
        }
      }

      boost::system::error_code error;
      const auto address = asio::ip::make_address(config_.bind_address, error);
      if (error) {
        throw std::invalid_argument("invalid VISS bind address: " +
                                    config_.bind_address);
      }
      const tcp::endpoint endpoint(address, config_.port);
      acceptor_.open(endpoint.protocol(), error);
      ThrowOnError(error, "open VISS listener");
      acceptor_.set_option(asio::socket_base::reuse_address(true), error);
      ThrowOnError(error, "configure VISS listener");
      acceptor_.bind(endpoint, error);
      ThrowOnError(error, "bind VISS listener");
      acceptor_.listen(asio::socket_base::max_listen_connections, error);
      ThrowOnError(error, "listen for VISS clients");
      bound_port_.store(acceptor_.local_endpoint().port());

      if (assignment_control_) {
        assignment_control_->Start();
      }

      work_guard_.emplace(asio::make_work_guard(io_context_));
      AcceptNext();
      network_thread_ = std::thread([this] { io_context_.run(); });
    } catch (...) {
      running_.store(false);
      boost::system::error_code ignored;
      acceptor_.close(ignored);
      if (assignment_control_) {
        assignment_control_->Stop();
      }
      work_guard_.reset();
      throw;
    }
  }

  void Stop() {
    if (!running_.exchange(false)) {
      return;
    }
    asio::post(io_context_, [this] {
      boost::system::error_code ignored;
      acceptor_.cancel(ignored);
      acceptor_.close(ignored);
      if (assignment_control_) {
        assignment_control_->Stop();
      }
      const auto sessions = sessions_;
      for (const auto &session : sessions) {
        session->Stop();
      }
    });
    work_guard_.reset();
    if (network_thread_.joinable()) {
      network_thread_.join();
    }
    io_context_.stop();
  }

  void NotifySnapshot() {
    if (!running_.load()) {
      return;
    }
    asio::post(io_context_, [this] {
      const auto sessions = sessions_;
      for (const auto &session : sessions) {
        session->PollSubscriptions();
      }
    });
  }

  std::uint16_t bound_port() const { return bound_port_.load(); }

  VissServerMetrics metrics() const {
    return {accepted_connections_.load(),
            rejected_connections_.load(),
            active_connections_.load(),
            requests_.load(),
            protocol_errors_.load(),
            subscription_events_.load(),
            dropped_subscription_events_.load(),
            coalesced_subscription_intervals_.load()};
  }

private:
  class Session : public std::enable_shared_from_this<Session> {
  public:
    Session(tcp::socket socket, ssl::context &tls_context,
            const LatestVssSignalStore &signal_store, VissServerConfig config,
            Impl &owner)
        : websocket_(beast::tcp_stream(std::move(socket)), tls_context),
          timer_(websocket_.get_executor()), signal_store_(signal_store),
          config_(std::move(config)), protocol_(config_.protocol_limits),
          owner_(owner) {}

    void Start() {
      beast::get_lowest_layer(websocket_)
          .expires_after(std::chrono::seconds(10));
      websocket_.next_layer().async_handshake(
          ssl::stream_base::server,
          [self = shared_from_this()](boost::system::error_code error) {
            self->OnTlsHandshake(error);
          });
    }

    void Stop() {
      if (finished_) {
        return;
      }
      boost::system::error_code ignored;
      timer_.cancel();
      beast::get_lowest_layer(websocket_).socket().cancel(ignored);
      beast::get_lowest_layer(websocket_)
          .socket()
          .shutdown(tcp::socket::shutdown_both, ignored);
      beast::get_lowest_layer(websocket_).socket().close(ignored);
      Finish();
    }

    void PollSubscriptions() {
      if (!accepted_ || finished_) {
        return;
      }
      if (media_) { PollMedia(); return; }
      const auto before = protocol_.metrics();
      const auto events = protocol_.CollectDueSubscriptionEvents(signal_store_);
      const auto after = protocol_.metrics();
      owner_.protocol_errors_.fetch_add(after.errors - before.errors);
      owner_.subscription_events_.fetch_add(after.subscription_events -
                                            before.subscription_events);
      owner_.coalesced_subscription_intervals_.fetch_add(
          after.coalesced_intervals - before.coalesced_intervals);
      for (const auto &event : events) {
        Enqueue(event, true);
      }
    }

    bool selected_bound() const {
      return access_.has_value() && IsSelectedBoundRole(access_->role);
    }

  private:
    struct OutboundMessage {
      std::string payload;
      bool subscription_event = false;
    };

    void OnTlsHandshake(boost::system::error_code error) {
      if (error) {
        if (error != asio::error::operation_aborted) {
          ++owner_.rejected_connections_;
        }
        Finish();
        return;
      }
      request_parser_.header_limit(8192);
      request_parser_.body_limit(65536);
      beast::get_lowest_layer(websocket_).expires_after(std::chrono::seconds(2));
      http::async_read(websocket_.next_layer(), input_buffer_, request_parser_,
                       [self = shared_from_this()](
                           boost::system::error_code read_error, std::size_t) {
                         self->OnUpgradeRequest(read_error);
                       });
    }

    void OnUpgradeRequest(boost::system::error_code error) {
      if (error) {
        ++owner_.rejected_connections_;
        Finish();
        return;
      }
      upgrade_request_ = request_parser_.release();
      const std::string target(upgrade_request_.target());
      const bool context_path=target.starts_with("/vision/v1/context");
      const bool result_path=target=="/vision/v1/results";
      if(context_path || result_path){
        if(websocket::is_upgrade(upgrade_request_) || input_buffer_.size()!=0 || upgrade_request_.chunked() ||
            (context_path && (!config_.vision_context_read || upgrade_request_.method()!=http::verb::get || !upgrade_request_.body().empty())) ||
            (result_path && (!config_.vision_assessment_publish || upgrade_request_.method()!=http::verb::post || upgrade_request_[http::field::content_type]!="application/json" || upgrade_request_.body().empty()))){
          RejectUpgrade(http::status::not_found);return;}
        const auto request=context_path?VisionRequestKind::Context:VisionRequestKind::Assessment;
        const auto access=owner_.AuthorizePeer(websocket_.next_layer().native_handle(),false,request);
        if(!access){RejectUpgrade(http::status::forbidden);return;}access_=*access;exchange_=request;
        VisionRequest(context_path,target);return;
      }
      const bool camera_path = upgrade_request_.target() == kVisionCameraPath;
      if (camera_path && (!config_.vision_camera ||
          upgrade_request_.method()!=http::verb::get || websocket::is_upgrade(upgrade_request_) ||
          !upgrade_request_.body().empty() || input_buffer_.size()!=0)) {
        RejectUpgrade(http::status::not_found);return;
      }
      const auto access=owner_.AuthorizePeer(websocket_.next_layer().native_handle(),camera_path);
      if(!access){RejectUpgrade(http::status::forbidden);return;}
      access_=*access;
      if(camera_path){
        media_=true;
        try { StartMedia(); } catch(const std::exception &) { Finish(); }
        return;
      }
      if(!upgrade_request_.body().empty()){RejectUpgrade();return;}
      protocol_=VissSessionProtocol(config_.protocol_limits,*access_,owner_.advisory_);
      const auto offered =
          upgrade_request_[http::field::sec_websocket_protocol];
      if (!websocket::is_upgrade(upgrade_request_) ||
          !OffersVissV3(std::string_view(offered.data(), offered.size()))) {
        RejectUpgrade();
        return;
      }

      websocket_.set_option(
          websocket::stream_base::timeout::suggested(beast::role_type::server));
      websocket_.set_option(websocket::stream_base::decorator(
          [](websocket::response_type &response) {
            response.set(http::field::sec_websocket_protocol, "VISSv3");
          }));
      websocket_.read_message_max(64 * 1024);
      beast::get_lowest_layer(websocket_).expires_never();
      websocket_.async_accept(
          upgrade_request_,
          [self = shared_from_this()](boost::system::error_code accept_error) {
            self->OnWebSocketAccept(accept_error);
          });
    }

    void VisionRequest(bool context,std::string_view target){
      namespace json=boost::json;
      http::status status=http::status::bad_request;std::string body="{\"schemaVersion\":1,\"state\":\"REJECTED\",\"reason\":\"REQUEST_REJECTED\"}";
      try {
        if(context){
          constexpr std::string_view prefix="/vision/v1/context?sourceId=";if(!target.starts_with(prefix))throw std::invalid_argument("query");
          auto query=target.substr(prefix.size());const auto separator=query.find("&sourceEpoch=");
          if(separator==std::string_view::npos)throw std::invalid_argument("query");const auto source=query.substr(0,separator);
          query.remove_prefix(separator+13);const auto frame_field=query.find("&frame=");
          if(frame_field==std::string_view::npos)throw std::invalid_argument("query");const auto epoch=query.substr(0,frame_field);const auto number=query.substr(frame_field+7);
          std::uint64_t frame=0;const auto parsed=std::from_chars(number.data(),number.data()+number.size(),frame);
          if(!IsCanonicalUuid(source)||!IsCanonicalUuid(epoch)||parsed.ec!=std::errc{}||parsed.ptr!=number.data()+number.size()||std::to_string(frame)!=number)throw std::invalid_argument("query");
          const auto value=config_.vision_camera->exchange()->Context(source,epoch,frame);
          if(value){status=http::status::ok;body=*value;}
          else{status=http::status::not_found;body="{\"schemaVersion\":1,\"state\":\"UNAVAILABLE\",\"reason\":\"CONTEXT_UNAVAILABLE\"}";}
        }else{
          const auto reason=config_.vision_camera->exchange()->Publish(upgrade_request_.body());status=http::status::accepted;
          body=json::serialize(json::object{{"schemaVersion",1},{"state","ACCEPTED"},{"reason",reason}});
        }
      }catch(const std::exception&){}
      rejection_.emplace(status,upgrade_request_.version());rejection_->set(http::field::content_type,"application/json");
      rejection_->set(http::field::cache_control,"no-store");rejection_->set(http::field::connection,"close");
      rejection_->body()=std::move(body);rejection_->prepare_payload();
      http::async_write(websocket_.next_layer(),*rejection_,[self=shared_from_this()](boost::system::error_code,std::size_t){self->Stop();});
    }

    void RejectUpgrade(http::status status=http::status::bad_request) {
      ++owner_.rejected_connections_;
      rejection_.emplace(status, upgrade_request_.version());
      rejection_->set(http::field::server, "carla-ego-runtime");
      rejection_->set(http::field::content_type, "text/plain");
      rejection_->keep_alive(false);
      rejection_->body() = "Gateway request rejected\n";
      rejection_->prepare_payload();
      http::async_write(
          websocket_.next_layer(), *rejection_,
          [self = shared_from_this()](boost::system::error_code, std::size_t) {
            self->Finish();
          });
    }

    void StartMedia() {
      const auto binding=config_.vision_camera->Open(access_->assignment_generation,owner_.LatestFrame());
      media_header_="HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=aos-front-v1\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\nX-Aos-Camera-Binding: "+binding+"\r\n\r\n";
      media_activity_=std::chrono::steady_clock::now();
      beast::get_lowest_layer(websocket_).expires_after(std::chrono::seconds(2));
      asio::async_write(websocket_.next_layer(),asio::buffer(media_header_),
        [self=shared_from_this()](boost::system::error_code error,std::size_t){
          if(error){self->Finish();return;}
          if(self->finished_)return;
          self->accepted_=true;++self->owner_.accepted_connections_;++self->owner_.active_connections_;
          self->PollMedia();self->SchedulePoll();
        });
    }

    void PollMedia() {
      if(finished_ || media_writing_)return;
      if(!config_.vision_camera->active() ||
          std::chrono::steady_clock::now()-media_activity_>std::chrono::seconds(2)){Stop();return;}
      media_frame_=config_.vision_camera->Latest(media_last_frame_);
      if(!media_frame_)return;
      media_part_="--aos-front-v1\r\nContent-Type: image/jpeg\r\nContent-Length: "+std::to_string(media_frame_->jpeg.size())+
        "\r\nX-Aos-Camera-Metadata: "+media_frame_->metadata+"\r\n\r\n";
      media_writing_=true;
      beast::get_lowest_layer(websocket_).expires_after(std::chrono::seconds(2));
      const std::array<asio::const_buffer,3> buffers{asio::buffer(media_part_),asio::buffer(media_frame_->jpeg),asio::buffer("\r\n",2)};
      asio::async_write(websocket_.next_layer(),buffers,
        [self=shared_from_this()](boost::system::error_code error,std::size_t){
          self->media_writing_=false;
          if(error){self->Finish();return;}
          self->media_last_frame_=self->media_frame_->frame;self->media_frame_.reset();
          self->media_activity_=std::chrono::steady_clock::now();
        });
    }

    void OnWebSocketAccept(boost::system::error_code error) {
      if (error) {
        ++owner_.rejected_connections_;
        Finish();
        return;
      }
      accepted_ = true;
      ++owner_.accepted_connections_;
      ++owner_.active_connections_;
      ReadNext();
      SchedulePoll();
    }

    void ReadNext() {
      if (finished_) {
        return;
      }
      websocket_.async_read(
          input_buffer_,
          [self = shared_from_this()](boost::system::error_code error,
                                      std::size_t) { self->OnRead(error); });
    }

    void OnRead(boost::system::error_code error) {
      if (error) {
        Finish();
        return;
      }
      const auto request = beast::buffers_to_string(input_buffer_.data());
      input_buffer_.consume(input_buffer_.size());
      ++owner_.requests_;
      const auto before = protocol_.metrics();
      const auto response = protocol_.HandleRequest(
          websocket_.got_text() ? request : std::string_view{}, signal_store_);
      const auto after = protocol_.metrics();
      owner_.protocol_errors_.fetch_add(after.errors - before.errors);
      if (!Enqueue(response.payload, false)) {
        return;
      }
      ReadNext();
    }

    bool Enqueue(std::string payload, bool subscription_event) {
      if (finished_) {
        return false;
      }
      if (outbound_.size() >= config_.max_pending_messages_per_client) {
        if (subscription_event) {
          ++owner_.dropped_subscription_events_;
          return true;
        }
        const auto event =
            std::find_if(std::next(outbound_.begin()), outbound_.end(),
                         [](const OutboundMessage &message) {
                           return message.subscription_event;
                         });
        if (event != outbound_.end()) {
          outbound_.erase(event);
          ++owner_.dropped_subscription_events_;
        } else {
          Stop();
          return false;
        }
      }
      const bool write_in_progress = !outbound_.empty();
      outbound_.push_back({std::move(payload), subscription_event});
      if (!write_in_progress) {
        WriteNext();
      }
      return true;
    }

    void WriteNext() {
      if (finished_ || outbound_.empty()) {
        return;
      }
      websocket_.text(true);
      websocket_.async_write(
          asio::buffer(outbound_.front().payload),
          [self = shared_from_this()](boost::system::error_code error,
                                      std::size_t) { self->OnWrite(error); });
    }

    void OnWrite(boost::system::error_code error) {
      if (error) {
        Finish();
        return;
      }
      outbound_.pop_front();
      WriteNext();
    }

    void SchedulePoll() {
      if (finished_) {
        return;
      }
      timer_.expires_after(std::chrono::milliseconds(25));
      timer_.async_wait(
          [self = shared_from_this()](boost::system::error_code error) {
            if (!error) {
              self->PollSubscriptions();
              self->SchedulePoll();
            }
          });
    }

    void Finish() {
      if (finished_) {
        return;
      }
      finished_ = true;
      timer_.cancel();
      if (accepted_) {
        --owner_.active_connections_;
      }
      if (access_.has_value()) {
        owner_.ReleaseRole(access_->role,media_,exchange_);
      }
      if(media_ && config_.vision_camera)config_.vision_camera->Close();
      owner_.Remove(shared_from_this());
    }

    websocket::stream<beast::ssl_stream<beast::tcp_stream>> websocket_;
    beast::flat_buffer input_buffer_;
    http::request<http::string_body> upgrade_request_;
    http::request_parser<http::string_body> request_parser_;
    std::optional<http::response<http::string_body>> rejection_;
    asio::steady_timer timer_;
    const LatestVssSignalStore &signal_store_;
    VissServerConfig config_;
    VissSessionProtocol protocol_;
    std::optional<VissSessionAccess> access_;
    Impl &owner_;
    std::deque<OutboundMessage> outbound_;
    bool accepted_ = false;
    bool finished_ = false;
    bool media_ = false;
    VisionRequestKind exchange_ = VisionRequestKind::None;
    bool media_writing_ = false;
    std::uint64_t media_last_frame_ = 0;
    std::string media_header_,media_part_;
    std::shared_ptr<const VisionJpegFrame> media_frame_;
    std::chrono::steady_clock::time_point media_activity_;
  };

  static void ThrowOnError(const boost::system::error_code &error,
                           std::string_view operation) {
    if (error) {
      throw std::runtime_error(std::string(operation) + ": " + error.message());
    }
  }

  std::optional<VissSessionAccess> AuthorizePeer(SSL *ssl_handle,bool media=false,VisionRequestKind exchange=VisionRequestKind::None) {
    if (!config_.strict_client_authentication) {
      if(media || exchange!=VisionRequestKind::None)return std::nullopt;
      return VissSessionAccess{};
    }
    std::unique_ptr<X509, decltype(&X509_free)> certificate(
        SSL_get1_peer_certificate(ssl_handle), X509_free);
    if (!certificate || SSL_get_verify_result(ssl_handle) != X509_V_OK) {
      return std::nullopt;
    }
    const auto identity = InspectVissClientCertificate(certificate.get());
    if (!identity.has_value() || !assignment_state_) {
      return std::nullopt;
    }
    const auto access = assignment_state_->Authorize(*identity);
    if (!access.has_value()) {
      return std::nullopt;
    }
    const auto index = RoleIndex(access->role);
    if(exchange!=VisionRequestKind::None){
      const bool enabled=exchange==VisionRequestKind::Context?config_.vision_context_read:config_.vision_assessment_publish;
      if(!config_.vision_camera || !enabled || access->role!=VissClientRole::SelectedPlatformUnit || !active_exchange_.Acquire(exchange))return std::nullopt;
      return access;
    }
    if(media){
      if(!config_.vision_camera || access->role!=VissClientRole::SelectedPlatformUnit || active_media_!=0)return std::nullopt;
      ++active_media_;return access;
    }
    if (index >= active_roles_.size() || active_roles_[index] != 0 ||
        ActiveStrictRoles() >= kStrictMaximumRoleConnections) {
      return std::nullopt;
    }
    ++active_roles_[index];
    return access;
  }

  void ReleaseRole(VissClientRole role,bool media=false,VisionRequestKind exchange=VisionRequestKind::None) {
    if(exchange!=VisionRequestKind::None){active_exchange_.Release(exchange);return;}
    if(media){if(active_media_>0)--active_media_;return;}
    if (!config_.strict_client_authentication) {
      return;
    }
    const auto index = RoleIndex(role);
    if (index < active_roles_.size() && active_roles_[index] != 0) {
      --active_roles_[index];
    }
  }

  std::uint64_t ActiveStrictRoles() const {
    std::uint64_t result = 0;
    for (const auto count : active_roles_) {
      result += count;
    }
    return result;
  }

  VissActiveRoleCounts ActiveRoleCounts() const {
    return {active_roles_[RoleIndex(VissClientRole::SelectedPlatformUnit)]+active_media_+active_exchange_.Count(),
            active_roles_[RoleIndex(VissClientRole::PlatformUpdateRuntime)],
            active_roles_[RoleIndex(VissClientRole::EngineeringDashboard)],
            active_roles_[RoleIndex(VissClientRole::QualificationClient)]};
  }

  std::uint64_t LatestFrame() const {
    const auto snapshot = signal_store_.Latest();
    return snapshot.has_value() ? snapshot->frame_id : 0;
  }

  void OnAssignmentMutation(VissAssignmentMutation mutation) {
    if (mutation == VissAssignmentMutation::None) {
      return;
    }
    advisory_->ResetAssignment();
    if(config_.vision_camera)config_.vision_camera->Close();
    const auto sessions = sessions_;
    for (const auto &session : sessions) {
      if (session->selected_bound()) {
        session->Stop();
      }
    }
  }

  void AcceptNext() {
    acceptor_.async_accept([this](boost::system::error_code error,
                                  tcp::socket socket) {
      if (!error) {
        if (sessions_.size() >= config_.max_clients) {
          ++rejected_connections_;
          boost::system::error_code ignored;
          socket.shutdown(tcp::socket::shutdown_both, ignored);
          socket.close(ignored);
        } else {
          auto session = std::make_shared<Session>(
              std::move(socket), tls_context_, signal_store_, config_, *this);
          sessions_.insert(session);
          session->Start();
        }
      }
      if (running_.load()) {
        AcceptNext();
      }
    });
  }

  void Remove(const std::shared_ptr<Session> &session) {
    sessions_.erase(session);
  }

  const LatestVssSignalStore &signal_store_;
  std::shared_ptr<QmAdvisoryGateway> advisory_ = std::make_shared<QmAdvisoryGateway>();
  VissServerConfig config_;
  asio::io_context io_context_;
  ssl::context tls_context_;
  tcp::acceptor acceptor_;
  using WorkGuard = asio::executor_work_guard<asio::io_context::executor_type>;
  std::optional<WorkGuard> work_guard_;
  std::thread network_thread_;
  std::set<std::shared_ptr<Session>> sessions_;
  std::unique_ptr<VissAssignmentState> assignment_state_;
  std::unique_ptr<VissAssignmentControl> assignment_control_;
  std::array<std::uint64_t, 5> active_roles_{};
  std::uint64_t active_media_=0;
  VisionRequestSlots active_exchange_;
  std::atomic<bool> running_{false};
  std::atomic<std::uint16_t> bound_port_{0};
  std::atomic<std::uint64_t> accepted_connections_{0};
  std::atomic<std::uint64_t> rejected_connections_{0};
  std::atomic<std::uint64_t> active_connections_{0};
  std::atomic<std::uint64_t> requests_{0};
  std::atomic<std::uint64_t> protocol_errors_{0};
  std::atomic<std::uint64_t> subscription_events_{0};
  std::atomic<std::uint64_t> dropped_subscription_events_{0};
  std::atomic<std::uint64_t> coalesced_subscription_intervals_{0};
};

VissServer::VissServer(const LatestVssSignalStore &signal_store,
                       VissServerConfig config)
    : impl_(std::make_unique<Impl>(signal_store, std::move(config))) {}

VissServer::~VissServer() = default;

void VissServer::Start() { impl_->Start(); }
void VissServer::Stop() { impl_->Stop(); }
void VissServer::NotifySnapshot() { impl_->NotifySnapshot(); }
std::uint16_t VissServer::bound_port() const { return impl_->bound_port(); }
VissServerMetrics VissServer::metrics() const { return impl_->metrics(); }

} // namespace carla_ego_runtime
