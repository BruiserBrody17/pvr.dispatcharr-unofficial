#include "StreamPropertyUtil.h"

#include "RedirectPolicy.h"

namespace dispatcharr
{

std::string BuildLiveStreamUrl(const std::string& baseUrl, const std::string& channelUuid)
{
  return baseUrl + "/proxy/ts/stream/" + channelUuid + "?output_format=mpegts|Connection=close";
}

std::string WithCertificateOption(const std::string& url, const std::string& baseUrl, bool verifySsl)
{
  if (verifySsl)
    return url;
  const size_t bar = url.find('|');
  const std::string plain = url.substr(0, bar);
  if (baseUrl.rfind("https://", 0) != 0 || !IsSameOrigin(plain, baseUrl))
    return url;
  return url + (bar == std::string::npos ? "|" : "&") + "verifypeer=false";
}

std::vector<StreamPropertyPair> BuildLiveChannelStreamProperties(int liveTimeshiftMode, const std::string& streamUrl)
{
  std::vector<StreamPropertyPair> properties;
  if (liveTimeshiftMode == kLiveTimeshiftServer)
  {
    properties.push_back({"isrealtimestream", "true"});
    return properties;
  }

  properties.push_back({"streamurl", streamUrl});
  properties.push_back({"isrealtimestream", "true"});
  properties.push_back({"mimetype", "video/mp2t"});

  if (liveTimeshiftMode == kLiveTimeshiftLocal)
  {
    properties.push_back({"inputstream", "inputstream.ffmpegdirect"});
    properties.push_back({"inputstream.ffmpegdirect.stream_mode", "timeshift"});
    properties.push_back({"inputstream.ffmpegdirect.is_realtime_stream", "true"});
  }

  return properties;
}

std::vector<StreamPropertyPair> BuildCatchupStreamProperties(const std::string& url, bool enableFfmpegdirectSeek)
{
  std::vector<StreamPropertyPair> properties;
  properties.push_back({"streamurl", url});
  properties.push_back({"isrealtimestream", "false"});
  properties.push_back({"mimetype", "video/mp2t"});

  if (enableFfmpegdirectSeek)
  {
    properties.push_back({"inputstream", "inputstream.ffmpegdirect"});
    properties.push_back({"inputstream.ffmpegdirect.is_realtime_stream", "false"});
  }

  return properties;
}

} // namespace dispatcharr
