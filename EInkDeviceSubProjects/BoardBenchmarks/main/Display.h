#pragma once
#include <Arduino.h>

class FDisplay 
{
public:
  virtual ~FDisplay() {}

  virtual bool Begin() = 0;
  virtual void Clear() = 0;
  
  void SetText(const String& _Text) { Text = _Text; };
  const String& GetText() { return Text; };
  virtual void Show(bool bWrapText = false) = 0;

private:
  String Text;
};
