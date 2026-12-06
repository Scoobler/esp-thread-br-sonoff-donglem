const sensitiveKey = /password|credential|backup|payload|content|dataset|tlv|ssid|network_key|network_name|extended_pan_id|pan_id|secret|token|cookie|auth/i;

export function redactSensitiveData(value, key = '') {
  if (sensitiveKey.test(key)) return '[REDACTED]';
  if (Array.isArray(value)) return value.map((entry) => redactSensitiveData(entry, key));
  if (value && typeof value === 'object') {
    return Object.fromEntries(Object.entries(value).map(([name, child]) => [name, redactSensitiveData(child, name)]));
  }
  return value;
}
