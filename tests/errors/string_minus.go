// ERROR 7: operator - not defined on string
package main

import "fmt"

func main() {
	s := "a" - "b"
	fmt.Println(s)
}
