// ERROR 7: mismatched types int and string
package main

import "fmt"

func main() {
	x := 1 + "a"
	fmt.Println(x)
}
